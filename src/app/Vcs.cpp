#include "Vcs.hpp"

#include "core/Process.hpp"
#include "core/Settings.hpp"

#include <tmui/App.hpp>

namespace cm {

namespace fs = std::filesystem;

Vcs::Vcs(tmui::App& app, const Settings& settings) : app_(app), settings_(settings)
{
    thread_ = std::thread([this] { worker(); });
}

Vcs::~Vcs()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        jobs_.clear();
    }
    wake_.notify_all();
    thread_.join();
}

void Vcs::run(std::function<void()> job)
{
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_one();
}

void Vcs::worker()
{
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_)
                return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        job();
    }
}

void Vcs::setRoot(const fs::path& projectRoot)
{
    ++generation_;
    repository_.clear();
    blocked_.clear();
    status_ = {};
    bases_.clear();
    asked_.clear();
    baseHead_.clear();
    reading_ = again_ = false;
    if (projectRoot.empty()) {
        if (onStatus)
            onStatus();
        return;
    }
    // Only the user's own settings say what runs
    const std::string chosen = settings_.getFromUser("git.path", std::string());
    git_ = findOnPath(chosen.empty() ? "git" : chosen);
    repository_ = findRepository(projectRoot);
    if (!repository_.empty() && !git_.empty()) {
        const std::vector<std::string> commands = repositoryCommands(git_, repository_);
        for (const std::string& key : commands)
            blocked_ += (blocked_.empty() ? "" : ", ") + key;
    }
    if (onStatus)
        onStatus();
    refresh();
}

void Vcs::refresh()
{
    if (!active())
        return;
    if (reading_) {
        again_ = true;
        return;
    }
    readStatus();
}

void Vcs::readStatus()
{
    reading_ = true;
    const int generation = generation_;
    const std::string git = git_;
    const fs::path root = repository_;
    std::weak_ptr<char> alive = alive_;
    run([this, generation, git, root, alive] {
        GitResult r = runGit(git, root, {"status", "--porcelain=v2", "--branch", "-z", "--untracked-files=normal",
                                              // Submodules are repositories of their own, with configs not checked
                                              "--ignore-submodules=all"});
        GitStatus status = r.exitCode == 0 ? parseStatus(r.out, root) : GitStatus{};
        const bool ok = r.exitCode == 0;
        app_.post([this, generation, alive, ok, status = std::move(status)]() mutable {
            if (alive.expired() || generation != generation_)
                return;
            reading_ = false;
            ++reads_;
            if (ok) {
                if (status.head != baseHead_) {
                    // A commit, a checkout: every base is old
                    baseHead_ = status.head;
                    bases_.clear();
                    asked_.clear();
                }
                // A file staged as added has its base now ("")
                for (auto it = bases_.begin(); it != bases_.end();)
                    it = !it->second && status.changeOf(it->first) == GitChange::Added ? bases_.erase(it) : std::next(it);
                status_ = std::move(status);
                if (onStatus)
                    onStatus();
            }
            if (again_) {
                again_ = false;
                readStatus();
            }
        });
    });
}

GitChange Vcs::changeOf(const fs::path& path) const
{
    if (!active())
        return GitChange::None;
    return status_.changeOf(path);
}

std::optional<std::string> Vcs::base(const fs::path& path)
{
    if (!active() || reads_ == 0)
        return std::nullopt;
    const fs::path relative = path.lexically_relative(repository_);
    if (relative.empty() || *relative.begin() == "..")
        return std::nullopt;
    const GitChange change = status_.changeOf(path);
    if (change == GitChange::Untracked || change == GitChange::Ignored)
        return std::nullopt;
    if (change == GitChange::Added)
        return std::string();
    if (const auto it = bases_.find(path); it != bases_.end())
        return it->second;
    if (asked_[path])
        return std::nullopt;
    asked_[path] = true;
    const int generation = generation_;
    const std::string head = baseHead_;
    const std::string git = git_;
    const fs::path root = repository_;
    std::weak_ptr<char> alive = alive_;
    run([this, generation, head, git, root, path, alive] {
        std::optional<std::string> text = headText(git, root, path);
        app_.post([this, generation, head, path, alive, text = std::move(text)]() mutable {
            if (alive.expired() || generation != generation_ || head != baseHead_)
                return;
            bases_[path] = std::move(text);
            if (onBase)
                onBase(path);
        });
    });
    return std::nullopt;
}

} // namespace cm
