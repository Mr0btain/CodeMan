#pragma once

// Running a CMake project's executables: the run configurations (RunConfigs.hpp), the one chosen, and the program
// running from it.
//
// - Run builds the configuration's target first (if it says to), then starts its executable with its arguments,
//   working folder and environment. A failed build doesn't run.
// - One program runs at a time: Run again stops it and starts over.
// - Its output (stdout and stderr together) streams a line at a time. "file:line: ..." in it, as assertions and test
//   frameworks print, becomes a clickable problem, as in the Build window. The Run window sends typed lines to its
//   input.
// - The configurations and the chosen one are kept in the session.
// - A JVM program runs one of two ways. Through JDT LS: compiled there, then `java` with the classpath it works out,
//   as a process. Or, for Kotlin (and Java in a project with Kotlin, which JDT LS can't compile), through kotlin-lsp's
//   debugger without debugging (DAP's noDebug): it builds with the project's Gradle and runs the class, and its
//   output comes as the session's output events. Such a program has no input.

#include "project/BuildOutput.hpp"
#include "project/RunConfigs.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Builds;
class CMakeProjects;
class DapClient;
class ProcessRunner;

class Runs {
public:
    enum class State { Idle, Building, Running, Exited, Failed, Stopped };

    Runs(tmui::App& app, CMakeProjects& cmake, Builds& builds);
    ~Runs();

    const std::vector<RunConfiguration>& configurations() const { return configs_; }
    /** Replaces them all (from the session, or the editor), keeping them in step with the targets */
    void setConfigurations(std::vector<RunConfiguration> configs);
    /** The chosen one, or null (a build-only target is chosen, or there are none) */
    const RunConfiguration* selected() const;
    const RunConfiguration* find(const std::string& name) const;
    /** Chooses a configuration by name, and its target for Build; empty chooses none */
    void select(const std::string& name);
    /** The CMake model changed: makes configurations for new executables */
    void modelChanged();

    /** Runs the chosen configuration; false (and onMessage says why) if it can't */
    bool run();
    bool run(const std::string& name);
    /** Stops the program, or the build it waits for */
    void stop();
    /** A build finished: starts the program that waited for it */
    void buildFinished(bool ok);
    /** Sends a line to the program's input */
    bool input(const std::string& line);
    /** The project closed or changed */
    void reset();
    /** The executable [config] runs, or empty and [why] says what's missing (not built, no target) */
    std::filesystem::path executable(const RunConfiguration& config, std::string& why) const;
    /** The environment [config] runs with: the toolchain's, then its own variables */
    std::vector<std::pair<std::string, std::string>> environment(const RunConfiguration& config) const;

    State state() const { return state_; }
    bool busy() const { return state_ == State::Building || state_ == State::Running; }
    bool running() const { return state_ == State::Running; }
    /** Typed lines can go to the program: it runs as a process of CodeMan's (not in kotlin-lsp) */
    bool acceptsInput() const { return running() && !dap_; }
    /** The configuration that runs or ran */
    const std::string& current() const { return current_; }
    int exitCode() const { return exitCode_; }
    const std::vector<BuildProblem>& problems() const { return problems_; }
    const std::string& output() const { return output_; }
    /** How many runs have ended, for tests */
    int runs() const { return runs_; }

    std::function<void()> onStart;
    std::function<void(const std::string& line, int problem)> onLine;
    std::function<void()> onChange;
    std::function<void(const std::string&)> onMessage;
    /** The program ended by itself (not stopped) */
    std::function<void(int exitCode)> onExited;

    /**
     * The Java (or, with [language] "kotlin", Kotlin) main classes changed: configurations for new ones, and generated
     * ones for gone ones dropped
     */
    void setJavaMains(const std::vector<JavaMainClass>& mains, const std::string& language = {});
    /** What a prepared Java program runs: its command (java, classpath, class, arguments), or why it can't */
    using JavaPrepared = std::function<void(std::vector<std::string> command, std::string why)>;
    /**
     * Gets a Java configuration ready: compiled, with its classpath and java worked out (by JDT LS), then [done] on the
     * UI thread. Set by the workbench
     */
    std::function<void(const RunConfiguration& config, JavaPrepared done)> prepareJava;

    /** [config] (a JVM one) runs through kotlin-lsp rather than JDT LS. Set by the workbench */
    std::function<bool(const RunConfiguration& config)> throughKotlin;
    /** A debug adapter listening on [port], and the launch request's arguments for it; or why there's none */
    using JvmSession = std::function<void(int port, nlohmann::json launch, std::string why)>;
    /**
     * Gets a kotlin-lsp session ready for [config]: its debugger's port, and the launch arguments ([debug] false:
     * noDebug). [done] runs on the UI thread. Set by the workbench
     */
    std::function<void(const RunConfiguration& config, bool debug, JvmSession done)> prepareKotlin;

private:
    void launch();
    void launchJava(const RunConfiguration& config);
    void launchKotlin(const RunConfiguration& config);
    void startSession(int port, nlohmann::json launch);
    void sessionEvent(const std::string& name, const nlohmann::json& body);
    void endSession();
    void startCommand(const std::vector<std::string>& command, const std::filesystem::path& dir,
                      const std::vector<std::pair<std::string, std::string>>& environment);
    void line(const std::string& text, bool parse = true);
    void finish(int exitCode);
    void changed();

    tmui::App& app_;
    CMakeProjects& cmake_;
    Builds& builds_;
    std::unique_ptr<ProcessRunner> runner_;
    std::vector<RunConfiguration> configs_;
    std::string selected_;
    std::string current_;
    State state_ = State::Idle;
    int exitCode_ = 0;
    int runs_ = 0;
    std::unique_ptr<BuildOutputParser> parser_;
    std::string partial_;
    std::string output_;
    std::vector<BuildProblem> problems_;
    std::chrono::steady_clock::time_point started_;
    // A Java configuration being got ready; bumped to drop an answer that's no longer wanted
    bool preparingJava_ = false;
    int javaGeneration_ = 0;
    // A kotlin-lsp session (noDebug) running the program; its exit code once it's said
    std::unique_ptr<DapClient> dap_;
    int exitSeen_ = -1;
    // For handlers posted from the session's reader thread
    std::shared_ptr<char> alive_ = std::make_shared<char>();
};

} // namespace cm
