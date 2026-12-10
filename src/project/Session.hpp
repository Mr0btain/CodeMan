#pragma once

// What CodeMan remembers between runs, kept in the user's data folder rather than in the project (so repositories
// stay clean): the recent projects, and for each project its open files, layout and open folders.

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

struct RecentProject {
    std::string path;
    std::string name;
    long long openedAt = 0; // seconds since the epoch
};

class RecentProjects {
public:
    explicit RecentProjects(std::filesystem::path file) : file_(std::move(file)) { load(); }
    const std::vector<RecentProject>& all() const { return projects_; }
    /** Moves [path] to the top (adding it), keeps the newest 20, saves */
    void opened(const std::filesystem::path& path);
    void remove(const std::string& path);

private:
    void load();
    void save() const;
    std::filesystem::path file_;
    std::vector<RecentProject> projects_;
};

struct SessionFile {
    std::string path; // relative to the project
    std::size_t caret = 0;
    float scroll = 0;
    int group = 0;
};

struct Session {
    std::vector<SessionFile> files;
    // The active file of each group, relative
    std::vector<std::string> active{""};
    int activeGroup = 0;
    int groups = 1;
    std::vector<std::string> expandedFolders;
    // Files opened lately, newest first, relative (Recent Files)
    std::vector<std::string> recentFiles;
    // Recent Locations, newest first: {"path" (relative), "line", "changed"}
    nlohmann::json recentLocations = nlohmann::json::array();
    float projectWidth = 280; // dp
    float splitRatio = 0.5f;
    bool projectVisible = true;
    // The tool windows' layout (ToolWindows::save); null in sessions from before Phase 2.5
    nlohmann::json toolWindows;
    // The CMake profile chosen, and whether the project is trusted to run its build scripts. Kept here, in CodeMan's
    // data folder, so a project can't declare itself trusted
    std::string cmakeProfile;
    // The project's JDK, as the user chose it (empty: picked by pickJdk)
    std::string jdk;
    bool trusted = false;
    // The repository's own commands (hooks, a signing program, a credential helper) the user let git run: each
    // answer's fingerprint from operationCommands() (values, hook paths and hashes), so any change is asked about
    // again. The latest few
    std::vector<std::string> gitAllowedCommands;
    // The target Build builds; empty: all of them
    std::string buildTarget;
    // Run configurations, and the one chosen
    nlohmann::json runConfigurations;
    std::string runConfiguration;
    // In a Gradle or Maven project, what the top bar's Run runs: {"task": true, "name": "app:run", "module": ""} for a
    // task or phase, {"task": false, "name": <run configuration>} for a main class. The last one run
    nlohmann::json javaRun;
    // Line, function and exception breakpoints (Breakpoints::toJson)
    nlohmann::json breakpoints;
    // The debugger's watches: expressions
    std::vector<std::string> watches;

    nlohmann::json toJson() const;
    static Session fromJson(const nlohmann::json& json);
};

/** Where a project's session lives: <dataDir>/projects/<name>-<hash of its path>/session.json */
std::filesystem::path sessionFileFor(const std::filesystem::path& dataDir, const std::filesystem::path& project);

Session loadSession(const std::filesystem::path& file);
bool saveSession(const std::filesystem::path& file, const Session& session);

} // namespace cm
