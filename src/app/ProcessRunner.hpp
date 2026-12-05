#pragma once

// A program running in the background, for builds and, later, running targets: its output (stdout and stderr together)
// arrives on the UI thread as it comes, then its exit code. Stopping it ends the program, and nothing more arrives.

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Process;

class ProcessRunner {
public:
    explicit ProcessRunner(tmui::App& app);
    ~ProcessRunner();

    /**
     * Starts [command] in [workingDir] with [environment] set over ours, stopping one that's running; false if it
     * didn't start
     */
    bool start(const std::vector<std::string>& command, const std::filesystem::path& workingDir,
               const std::vector<std::pair<std::string, std::string>>& environment = {});
    /** Sends [text] to its input; false if it isn't running or stopped reading */
    bool write(const std::string& text);
    /** Ends the program; onExit isn't called */
    void stop();
    bool running() const { return running_; }

    std::function<void(const std::string& chunk)> onOutput;
    std::function<void(int exitCode)> onExit;

private:
    void join();

    tmui::App& app_;
    std::thread worker_;
    std::shared_ptr<Process> process_;
    bool running_ = false;
    // Tells the worker's posts apart from an earlier run's
    int generation_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

/** The command as a shell would show it: "$ cmake --build "my dir"" */
std::string showCommand(const std::vector<std::string>& command);

} // namespace cm
