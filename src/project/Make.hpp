#pragma once

// Projects without CMake, as data: Makefile projects, and folders that only have a compile_commands.json.
//
// - A Makefile project's targets come from make's database (`make -pRrq .DEFAULT`): the rules of the top Makefile and
//   what it includes, without files that aren't targets, pattern rules, special targets and object files.
// - Its compile_commands.json comes from a dry run (`make -n -B -k -w`): each compiler command make would run, in the
//   folder it would run in. Link and `ar` commands tell executables and libraries apart, and where they're written.
// Running make and reacting to it is the app's (CMakeProjects).

#include "project/CMake.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

/** The Makefile make reads in [root] (GNUmakefile, makefile, Makefile, in its order), or empty */
std::filesystem::path findMakefile(const std::filesystem::path& root);

/** Whether [root] is a Makefile project: it has a Makefile and no CMakeLists.txt */
bool isMakefileProject(const std::filesystem::path& root);

/**
 * The compile_commands.json a project has of its own: in [root], or in one of its folders (build, out and builddir
 * first, then the others by name; hidden ones left out). Empty if there's none
 */
std::filesystem::path findCompileCommands(const std::filesystem::path& root);

/** `make -pRrq .DEFAULT`: the database, without building anything */
std::vector<std::string> makeDatabaseCommand(const std::string& make);
/** `make -n -B -k -w`: what a full build would run, without running it */
std::vector<std::string> makeDryRunCommand(const std::string& make);
/**
 * The command that builds [target] (empty: the default goal) with [jobs] jobs. Rebuild makes everything again (-B);
 * Clean makes the clean target
 */
std::vector<std::string> makeBuildCommand(const std::string& make, const std::string& target, BuildAction action,
                                          int jobs);

struct MakeDatabase {
    bool ok = false;
    /** The targets to show: the default goal first, then in the order the Makefile names them */
    std::vector<std::string> targets;
    /** Those declared .PHONY */
    std::vector<std::string> phony;
    std::string defaultGoal;
    /** MAKEFILE_LIST: the Makefile and what it includes, absolute */
    std::vector<std::filesystem::path> makefiles;
};

/** Reads `make -p`'s output, for the project in [root] whose Makefile says [makefileText] (for the order) */
MakeDatabase parseMakeDatabase(std::string_view output, const std::filesystem::path& root,
                               std::string_view makefileText = {});

struct MakeOutput {
    enum class Kind { Executable, SharedLibrary, StaticLibrary };
    Kind kind = Kind::Executable;
    /** Absolute */
    std::filesystem::path path;
};

struct MakeDryRun {
    /** compile_commands.json's entries: directory, arguments, file (absolute) */
    nlohmann::json commands = nlohmann::json::array();
    /** What link and ar commands write */
    std::vector<MakeOutput> outputs;
    /** make's own errors ("make: *** No rule to make target …") */
    std::vector<std::string> errors;
};

/** Reads `make -n -w`'s output; make started in [root] */
MakeDryRun parseMakeDryRun(std::string_view output, const std::filesystem::path& root);

/**
 * [line] split into the commands a shell would run (at ;, &&, ||, | and &), each into words as a POSIX shell reads
 * them. Redirections are left out; nothing is expanded
 */
std::vector<std::vector<std::string>> splitShellCommands(std::string_view line);

/**
 * The project model of a Makefile project: [database]'s targets, typed by what [dryRun] says they write. A target
 * whose name is an executable or library a link or ar command writes (relative to [root]) is one, with that as its
 * artifact; the rest are UTILITY targets
 */
CMakeModel makeModel(const MakeDatabase& database, const MakeDryRun& dryRun, const std::filesystem::path& root);

} // namespace cm
