#pragma once

// Building a CMake project: Build, Rebuild and Clean, for one target or all of them, with `cmake --build`.
//
// - The target Build uses is chosen in the top bar, and kept with the session. Empty means all targets.
// - A build waits for a configure that's running, and starts once it's done. A project that failed to configure is
//   configured again first. One that isn't trusted doesn't build: building runs its code too.
// - Output streams a line at a time; compiler and linker messages become problems (BuildOutputParser) that the Build
//   window makes clickable.

#include "project/BuildOutput.hpp"
#include "project/CMake.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class CMakeProjects;
class ProcessRunner;

class Builds {
public:
    enum class State { Idle, Waiting, Building, Succeeded, Failed, Stopped };

    Builds(tmui::App& app, CMakeProjects& cmake);
    ~Builds();

    /** The target Build builds; empty: all of them */
    const std::string& target() const { return target_; }
    void setTarget(const std::string& target);
    /** The targets that can be built, executables first */
    std::vector<const CMakeTarget*> targets() const;

    /** Builds the chosen target; false (and onMessage says why) if it can't */
    bool build(BuildAction action = BuildAction::Build) { return build(target_, action); }
    bool build(const std::string& target, BuildAction action);
    /**
     * Runs another build tool's [command] in [folder] ("Gradle build", "./gradlew --console=plain build"), with
     * [environment] over ours, as a build: its output and problems in the Build window. The caller checks trust
     */
    bool runCommand(const std::string& title, const std::vector<std::string>& command, const std::filesystem::path& folder,
                    const std::vector<std::pair<std::string, std::string>>& environment = {});
    void stop();
    /** The CMake project's state changed: starts a build that was waiting for a configure */
    void cmakeChanged();
    /** The project closed or changed: stops a build and forgets the last */
    void reset();

    State state() const { return state_; }
    bool busy() const { return state_ == State::Waiting || state_ == State::Building; }
    /** What runs or ran: "Build demo", "Rebuild all targets", "Clean" */
    const std::string& title() const { return title_; }
    const std::vector<BuildProblem>& problems() const { return problems_; }
    int errors() const { return errors_; }
    int warnings() const { return warnings_; }
    const std::string& output() const { return output_; }
    /** How many builds have finished, for tests */
    int runs() const { return runs_; }

    /** A build started: clear the output */
    std::function<void()> onStart;
    /** A line of output; [problem] is its index in problems(), or -1 */
    std::function<void(const std::string& line, int problem)> onLine;
    std::function<void()> onChange;
    std::function<void(const std::string&)> onMessage;
    /** A build ended (not when stopped) */
    std::function<void(bool ok)> onFinished;

private:
    void run();
    void line(const std::string& text);
    void finish(int exitCode);
    void setState(State state);

    tmui::App& app_;
    CMakeProjects& cmake_;
    std::unique_ptr<ProcessRunner> runner_;
    std::string target_;
    State state_ = State::Idle;
    // What's waiting for a configure, or running
    std::string building_;
    BuildAction action_ = BuildAction::Build;
    std::string title_;
    std::unique_ptr<BuildOutputParser> parser_;
    std::string partial_;
    std::string output_;
    std::vector<BuildProblem> problems_;
    int errors_ = 0, warnings_ = 0;
    int runs_ = 0;
    std::chrono::steady_clock::time_point started_;
};

} // namespace cm
