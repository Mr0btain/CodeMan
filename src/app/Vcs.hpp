#pragma once

// The project's git repository, as the workbench shows it: the status (each file's change, the branch) and HEAD's
// text of open files, for the gutter's changed-line markers. Git runs on a worker thread, one command at a time;
// results arrive on the UI thread.
//
// - The repository is the one the project's folder is in (it may be a folder of a bigger one).
// - Status is read when the project opens, after a save, and when files or .git change on disk (debounced).
// - git is git.path from the user's settings, or git on PATH. If the repository's own config would have git run a
//   command (repositoryCommands), git isn't run in it, and blocked() says why.

#include "vcs/Git.hpp"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Settings;

class Vcs {
public:
    Vcs(tmui::App& app, const Settings& settings);
    ~Vcs();

    /** The project's folder (empty: none); finds its repository and reads its status */
    void setRoot(const std::filesystem::path& projectRoot);
    /** Reads the status again (now, or after the one running) */
    void refresh();

    /** A git repository, and git to read it */
    bool active() const { return !repository_.empty() && blocked_.empty() && !git_.empty(); }
    const std::filesystem::path& repository() const { return repository_; }
    /** Why git doesn't run in this repository: its config's command settings; empty if it does */
    const std::string& blocked() const { return blocked_; }
    const GitStatus& status() const { return status_; }
    /** Statuses read so far: for tests */
    int reads() const { return reads_; }
    GitChange changeOf(const std::filesystem::path& path) const;

    /**
     * What [path]'s lines are compared to: HEAD's text, "" for a file added since, nullopt when there's nothing to
     * compare (untracked, outside the repository, not read yet). A first ask reads it and calls onBase when it's in
     */
    std::optional<std::string> base(const std::filesystem::path& path);

    const std::string& git() const { return git_; }

    using Done = std::function<void(const GitResult&)>;
    /**
     * Runs `git [args]` in the repository (with [input] on stdin), then [done] on the UI thread with its output
     * (stderr in it), then reads the status again. Commands run one at a time, in order
     */
    void command(std::vector<std::string> args, std::optional<std::string> input, Done done);
    void stage(const std::vector<std::filesystem::path>& paths, Done done = {});
    void unstage(const std::vector<std::filesystem::path>& paths, Done done = {});
    /** Commits what's staged with [message]; [amend] replaces the last commit instead */
    void commit(const std::string& message, bool amend, bool repositoryCommands, Done done);
    /** The last commit's message, for Amend */
    void lastMessage(std::function<void(const std::string&)> done);
    /**
     * Runs [work] on git's thread; what it returns runs on the UI thread after, unless the project changed. For
     * reads that need several git calls (a diff's two texts)
     */
    void background(std::function<std::function<void()>()> work);
    /** Commands queued or running */
    int pending() const { return pending_; }

    /**
     * Runs `git [args]` that reaches a remote (fetch, pull, push) on a thread of its own, so a slow remote never
     * holds up status; then [done] on the UI thread, then reads the status again. One at a time
     */
    void network(std::vector<std::string> args, std::string what, Done done);
    /** What the network command running is ("Pushing"); empty if none */
    const std::string& networking() const { return networking_; }
    /** Stops the network command running; its [done] gets a failure */
    void cancelNetwork();

    /** The status changed */
    std::function<void()> onStatus;
    /** HEAD's text of [path] arrived */
    std::function<void(const std::filesystem::path&)> onBase;

private:
    void run(std::function<void()> job);
    void worker(bool network);
    void readStatus();

    tmui::App& app_;
    const Settings& settings_;
    std::string git_;
    std::filesystem::path repository_;
    std::string blocked_;
    GitStatus status_;
    int reads_ = 0;
    int pending_ = 0;
    bool reading_ = false;
    bool again_ = false;
    int generation_ = 0;
    // HEAD's texts, for the HEAD they were read at
    std::string baseHead_;
    std::map<std::filesystem::path, std::optional<std::string>> bases_;
    std::map<std::filesystem::path, bool> asked_;

    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> jobs_;
    bool stopping_ = false;
    // Fetch, pull and push
    std::thread networkThread_;
    std::deque<std::function<void()>> networkJobs_;
    class Process* networkProcess_ = nullptr; // under mutex_
    bool networkCancelled_ = false;           // under mutex_
    std::string networking_;
    std::shared_ptr<char> alive_ = std::make_shared<char>();
};

} // namespace cm
