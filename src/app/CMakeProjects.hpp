#pragma once

// The open project as CMake sees it, when it has a CMakeLists.txt:
//
// - Profiles: its configure presets, or a Debug profile in cmake-build-debug. The one chosen is kept with the session.
// - Configuring: cmake runs in the background when the project opens, when the profile changes, on Reload, and when
//   one of the project's CMake files changes on disk (cmake.autoReload). Its output streams to the CMake tool window.
// - The model: targets, their sources and outputs, from CMake's File API reply.
// - compile_commands.json: language servers that take one (clangd) are pointed at the build folder.
//
// The program is cmake.path from the user's settings (a project can't choose what runs), or cmake on PATH.
//
// Configuring runs the project's own CMake code, which can run any command. So nothing runs until the project is
// trusted: CodeMan asks once, and Reload counts as yes. Trust is kept in CodeMan's data folder, never the project's.

#include "project/CMake.hpp"
#include "project/Toolchains.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Process;
class Settings;

class CMakeProjects {
public:
    enum class State { None, Untrusted, Configuring, Ready, Failed };

    CMakeProjects(tmui::App& app, Settings& settings);
    ~CMakeProjects();

    /**
     * A project opened ([root]; empty when it closed). [profile] is the one its session chose. Configures it if
     * [trusted]; otherwise waits for trust()
     */
    void setRoot(const std::filesystem::path& root, const std::string& profile, bool trusted);
    bool trusted() const { return trusted_; }
    /** Trusts the project and configures it */
    void trust();
    bool active() const { return !root_.empty(); }
    const std::filesystem::path& root() const { return root_; }

    const std::vector<CMakeProfile>& profiles() const { return profiles_; }
    /** The chosen profile, or null without a CMake project */
    const CMakeProfile* profile() const;
    /** Chooses a profile by name and configures it */
    void setProfile(const std::string& name);

    /** Configures now (Reload CMake Project), trusting the project; a run already going is stopped first */
    void reload();
    /** Stops a configure that's running */
    void stop();
    /** Folders changed on disk: reconfigures if one of the project's CMake files did (and cmake.autoReload is on) */
    void foldersChanged(const std::set<std::filesystem::path>& folders);

    /** The cmake program: cmake.path from the user's settings, or "cmake" */
    std::string program() const;

    /** The toolchains on this system, found the first time they're asked for ([refresh]: again) */
    const std::vector<Toolchain>& toolchains(bool refresh = false);
    /** The toolchain chosen in cmake.toolchain and found on this system; null for CMake's choice */
    const Toolchain* toolchain();
    /** Variables the toolchain needs (MSVC's developer environment), for cmake, builds, tests and programs */
    const Environment& environment() const { return environment_; }
    /** Settings changed: a different toolchain means other build folders, configured again */
    void settingsChanged();

    State state() const { return state_; }
    bool busy() const { return state_ == State::Configuring; }
    /** The last good model; it stays while a reconfigure runs or after one fails */
    const CMakeModel& model() const { return model_; }
    /** The last run's output */
    const std::string& output() const { return output_; }
    /** How many configures have finished, for tests */
    int runs() const { return runs_; }

    /** State or model changed */
    std::function<void()> onChange;
    /** A run started (true: clear the output) or more output came */
    std::function<void(const std::string& text, bool start)> onOutput;
    /** The folder with compile_commands.json, for language servers; empty when there's none */
    std::function<void(const std::filesystem::path& folder)> onCompileCommands;
    std::function<void(const std::string&)> onMessage;
    /** The project became trusted: keep that */
    std::function<void()> onTrusted;

private:
    void configure();
    void finish(int generation, int exitCode, CMakeModel model);
    void joinWorker();
    void recordTimes();
    /** The profiles from the presets, or the default one in a folder for the chosen toolchain */
    void loadProfiles();

    tmui::App& app_;
    Settings& settings_;
    std::filesystem::path root_;
    std::vector<CMakeProfile> profiles_;
    std::string profileName_;
    bool trusted_ = false;
    State state_ = State::None;
    CMakeModel model_;
    std::string output_;
    int runs_ = 0;
    // The worker running cmake; generation_ tells its posts apart from an earlier run's
    std::thread worker_;
    std::shared_ptr<Process> process_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    int generation_ = 0;
    // The project's CMake files' times at the last configure, to tell a real change from the watcher's noise
    std::map<std::filesystem::path, std::filesystem::file_time_type> times_;
    std::vector<Toolchain> toolchains_;
    bool detected_ = false;
    // cmake.toolchain when the profiles were made, and the environment for it
    std::string toolchainId_;
    Environment environment_;
    bool environmentReady_ = true;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
