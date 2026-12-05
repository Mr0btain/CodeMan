#include "CMakeProjects.hpp"

#include "core/Process.hpp"
#include "core/Settings.hpp"

#include <tmui/App.hpp>

namespace cm {

namespace fs = std::filesystem;

CMakeProjects::CMakeProjects(tmui::App& app, Settings& settings) : app_(app), settings_(settings) {}

CMakeProjects::~CMakeProjects()
{
    alive_.reset();
    joinWorker();
}

const CMakeProfile* CMakeProjects::profile() const
{
    for (const CMakeProfile& p : profiles_)
        if (p.name == profileName_)
            return &p;
    return nullptr;
}

std::string CMakeProjects::program() const
{
    // What runs comes from the user's settings only
    const std::string cmake = settings_.getFromUser("cmake.path", std::string());
    return cmake.empty() ? "cmake" : cmake;
}

void CMakeProjects::joinWorker()
{
    if (!worker_.joinable())
        return;
    if (process_)
        process_->terminate(); // its output ends, and the worker's wait() returns
    worker_.join();
    process_.reset();
}

void CMakeProjects::setRoot(const fs::path& root, const std::string& profile, bool trusted)
{
    trusted_ = trusted;
    joinWorker();
    ++generation_;
    model_ = {};
    times_.clear();
    output_.clear();
    profiles_.clear();
    root_ = isCMakeProject(root) ? root : fs::path();
    if (!active()) {
        state_ = State::None;
        if (onCompileCommands)
            onCompileCommands({});
        if (onChange)
            onChange();
        return;
    }
    std::vector<std::string> errors;
    profiles_ = cmakeProfiles(root_, &errors);
    for (const std::string& e : errors)
        if (onMessage)
            onMessage("CMake presets: " + e);
    profileName_ = profiles_.front().name;
    for (const CMakeProfile& p : profiles_)
        if (p.name == profile)
            profileName_ = profile;
    if (!trusted_) {
        state_ = State::Untrusted;
        output_ = "This project's CMake files haven't run yet: they can run any command, so CodeMan waits until you "
                  "trust the project.\n";
        if (onOutput) {
            onOutput("", true);
            onOutput(output_, false);
        }
        if (onCompileCommands)
            onCompileCommands({});
        if (onChange)
            onChange();
        return;
    }
    // What the last configure found, at once: targets, and compile_commands.json for the language servers that start
    // as the files open. Then configure again, as CLion does
    if (const CMakeProfile* p = this->profile()) {
        CMakeModel last = readCMakeReply(p->buildDir, root_, p->buildType);
        if (last.ok) {
            model_ = std::move(last);
            recordTimes();
        }
    }
    if (onCompileCommands)
        onCompileCommands(model_.compileCommands.empty() ? fs::path() : model_.compileCommands.parent_path());
    configure();
}

void CMakeProjects::setProfile(const std::string& name)
{
    if (!active() || name == profileName_)
        return;
    for (const CMakeProfile& p : profiles_)
        if (p.name == name) {
            profileName_ = name;
            model_ = {};
            times_.clear();
            if (trusted_)
                configure();
            else if (onChange)
                onChange();
            return;
        }
}

void CMakeProjects::trust() { reload(); }

void CMakeProjects::reload()
{
    if (!active())
        return;
    if (!trusted_) {
        trusted_ = true;
        if (onTrusted)
            onTrusted();
    }
    // The presets may have changed too
    std::vector<std::string> errors;
    profiles_ = cmakeProfiles(root_, &errors);
    for (const std::string& e : errors)
        if (onMessage)
            onMessage("CMake presets: " + e);
    if (!profile())
        profileName_ = profiles_.front().name;
    configure();
}

void CMakeProjects::stop()
{
    if (!busy())
        return;
    joinWorker();
    ++generation_; // what the stopped run posts is dropped
    output_ += "\nStopped.\n";
    if (onOutput)
        onOutput("\nStopped.\n", false);
    state_ = State::Failed;
    if (onChange)
        onChange();
}

void CMakeProjects::configure()
{
    joinWorker();
    const CMakeProfile* p = profile();
    if (!p)
        return;
    const int generation = ++generation_;
    state_ = State::Configuring;
    output_.clear();
    if (onOutput)
        onOutput("", true);
    auto fail = [&](const std::string& why) {
        state_ = State::Failed;
        output_ += why + "\n";
        if (onOutput)
            onOutput(why + "\n", false);
        if (onMessage)
            onMessage(why);
        if (onChange)
            onChange();
    };
    // What runs comes from the user's settings only
    const std::string cmake = program();
    if (findOnPath(cmake).empty()) {
        fail("CMake wasn't found. Install it, or set cmake.path in your settings.");
        return;
    }
    if (!writeCMakeQuery(p->buildDir)) {
        fail("Couldn't write CMake's query in " + p->buildDir.string());
        return;
    }
    const std::vector<std::string> command = cmakeConfigureCommand(cmake, root_, *p, !findOnPath("ninja").empty());
    std::string shown = "$";
    for (const std::string& arg : command)
        shown += " " + (arg.find(' ') == std::string::npos ? arg : "\"" + arg + "\"");
    output_ = shown + "\n";
    if (onOutput)
        onOutput(output_, false);
    std::shared_ptr<Process> process(Process::start(command, root_.string(), true, true).release());
    if (!process) {
        fail("CMake didn't start (" + cmake + ")");
        return;
    }
    process_ = process;
    if (onChange)
        onChange();

    const std::weak_ptr<char> alive = alive_;
    worker_ = std::thread([this, alive, process, generation, buildDir = p->buildDir, root = root_, buildType = p->buildType] {
        auto post = [&](std::function<void()> work) {
            app_.post([this, alive, generation, work = std::move(work)] {
                if (!alive.expired() && generation == generation_)
                    work();
            });
        };
        char buffer[4096];
        while (const std::size_t n = process->read(buffer, sizeof buffer)) {
            std::string chunk(buffer, n);
            post([this, chunk] {
                output_ += chunk;
                if (onOutput)
                    onOutput(chunk, false);
            });
        }
        const int code = process->wait();
        CMakeModel model = code == 0 ? readCMakeReply(buildDir, root, buildType) : CMakeModel{};
        post([this, generation, code, model = std::move(model)]() mutable { finish(generation, code, std::move(model)); });
    });
}

void CMakeProjects::finish(int generation, int exitCode, CMakeModel model)
{
    if (generation != generation_)
        return;
    if (worker_.joinable())
        worker_.join(); // it posted this as its last act
    process_.reset();
    ++runs_;
    std::string tail;
    if (exitCode != 0) {
        state_ = State::Failed;
        tail = "\nCMake exited with code " + std::to_string(exitCode) + ".\n";
        if (onMessage)
            onMessage("CMake couldn't configure the project; its output is in the CMake window");
    } else if (!model.ok) {
        state_ = State::Failed;
        tail = "\n" + model.error + "\n";
    } else {
        state_ = State::Ready;
        model_ = std::move(model);
        recordTimes();
        std::size_t executables = 0;
        for (const CMakeTarget& t : model_.targets)
            executables += t.type == "EXECUTABLE";
        tail = "\nFound " + std::to_string(model_.targets.size()) + (model_.targets.size() == 1 ? " target" : " targets") +
               ", " + std::to_string(executables) + (executables == 1 ? " executable" : " executables") + ".\n";
        if (onCompileCommands)
            onCompileCommands(model_.compileCommands.empty() ? fs::path() : model_.compileCommands.parent_path());
    }
    output_ += tail;
    if (onOutput)
        onOutput(tail, false);
    if (onChange)
        onChange();
}

void CMakeProjects::recordTimes()
{
    times_.clear();
    std::vector<fs::path> files = model_.cmakeFiles;
    files.push_back(root_ / "CMakePresets.json");
    files.push_back(root_ / "CMakeUserPresets.json");
    files.push_back(root_ / "CMakeLists.txt");
    for (const fs::path& f : files) {
        std::error_code ec;
        const auto time = fs::last_write_time(f, ec);
        times_[f.lexically_normal()] = ec ? fs::file_time_type::min() : time;
    }
}

void CMakeProjects::foldersChanged(const std::set<fs::path>& folders)
{
    if (!active() || !trusted_ || busy() || times_.empty() || !settings_.get("cmake.autoReload", true))
        return;
    std::set<fs::path> changed;
    for (const fs::path& f : folders)
        changed.insert(f.lexically_normal());
    for (const auto& [file, time] : times_) {
        if (!changed.count(file.parent_path()))
            continue;
        std::error_code ec;
        const auto now = fs::last_write_time(file, ec);
        if ((ec ? fs::file_time_type::min() : now) != time) {
            reload();
            return;
        }
    }
}

} // namespace cm
