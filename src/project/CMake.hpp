#pragma once

// CMake projects, as data: the profiles a project can be configured with, the command that configures one, and the
// project model CMake writes through its File API (targets, their sources and outputs, and the CMake files that
// define them). Running cmake and reacting to it is the app's (CMakeProjects).

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

/** A way to configure the project: one of its configure presets, or CodeMan's default */
struct CMakeProfile {
    /** The preset's name, or "Debug" */
    std::string name;
    /** What to show: the preset's displayName, or its name */
    std::string displayName;
    bool preset = false;
    std::filesystem::path buildDir;
    /** CMAKE_BUILD_TYPE, if the profile sets it */
    std::string buildType;
    /** The toolchain it's configured with (Toolchain::id); empty for CMake's choice or a preset's */
    std::string toolchain;
};

/**
 * The profiles for the project in [root]: the configure presets of CMakePresets.json and CMakeUserPresets.json that
 * aren't hidden and whose condition holds on this system, in file order; or, without presets, one "Debug" profile in
 * cmake-build-debug, as CLion makes. [errors] hears what's wrong with the preset files
 */
std::vector<CMakeProfile> cmakeProfiles(const std::filesystem::path& root, std::vector<std::string>* errors = nullptr);

/** Whether [root] is a CMake project (it has a CMakeLists.txt) */
bool isCMakeProject(const std::filesystem::path& root);

/**
 * The command that configures [profile]: with compile_commands.json on, and Ninja for a new default build folder when
 * it's installed. [cmake] is the program
 */
std::vector<std::string> cmakeConfigureCommand(const std::string& cmake, const std::filesystem::path& root,
                                               const CMakeProfile& profile, bool ninja,
                                               const std::vector<std::string>& extra = {});

/** Whether [generator] builds several configurations in one folder (Visual Studio, Xcode, Ninja Multi-Config) */
bool isMultiConfigGenerator(const std::string& generator);

/** What a build does */
enum class BuildAction { Build, Rebuild, Clean };

/**
 * The command that builds [target] (empty: all of them) in [buildDir]; [configuration] is passed for a multi-config
 * [generator]. Rebuild cleans first; Clean builds the clean target
 */
std::vector<std::string> cmakeBuildCommand(const std::string& cmake, const std::filesystem::path& buildDir,
                                           const std::string& target, BuildAction action,
                                           const std::string& generator = {}, const std::string& configuration = {});

/** Asks CMake, through its File API, to describe the project at the next configure. False if it couldn't be written */
bool writeCMakeQuery(const std::filesystem::path& buildDir);

struct CMakeTarget {
    std::string name;
    /** EXECUTABLE, STATIC_LIBRARY, SHARED_LIBRARY, MODULE_LIBRARY, OBJECT_LIBRARY, INTERFACE_LIBRARY or UTILITY */
    std::string type;
    /** What it builds, absolute */
    std::vector<std::filesystem::path> artifacts;
    /** Its sources, absolute; generated ones left out */
    std::vector<std::filesystem::path> sources;
    /** The source folder whose CMakeLists.txt defines it */
    std::filesystem::path folder;
};

struct CMakeModel {
    bool ok = false;
    std::string error;
    std::string generator;
    std::string cmakeVersion;
    /** The configuration read (CMAKE_BUILD_TYPE, or the first of a multi-config generator's) */
    std::string configuration;
    std::vector<CMakeTarget> targets;
    /** The project's own CMake files (CMakeLists.txt, included .cmake files, presets): editing one means reconfiguring */
    std::vector<std::filesystem::path> cmakeFiles;
    /** Where compile_commands.json is, if CMake wrote one */
    std::filesystem::path compileCommands;

    const CMakeTarget* target(const std::string& name) const;
};

/** Reads the File API reply in [buildDir] for the project in [sourceDir]; [buildType] picks a configuration */
CMakeModel readCMakeReply(const std::filesystem::path& buildDir, const std::filesystem::path& sourceDir,
                          const std::string& buildType = {});

/** "executable", "static library", ... for a target type */
std::string describeTargetType(const std::string& type);

} // namespace cm
