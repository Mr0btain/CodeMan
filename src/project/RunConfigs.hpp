#pragma once

// Run configurations: what Run starts. Each names a CMake executable target, with program arguments, a working folder
// and environment variables. CodeMan makes one for each executable target, as CLion does; one the user edits is theirs
// and stays when its target goes. They're kept in the project's session, in CodeMan's data folder.

#include "project/CMake.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cm {

struct RunConfiguration {
    std::string name;
    /** The CMake target whose executable runs */
    std::string target;
    /** As a shell would read them: spaces split, quotes group, backslash escapes */
    std::string arguments;
    /** Empty: the executable's folder. A relative folder is relative to the project */
    std::string workingDir;
    /** NAME=value pairs, one per line or separated by ';' */
    std::string environment;
    /** Builds the target first */
    bool buildFirst = true;
    /** Made from a target, and dropped when it goes; editing it makes it the user's */
    bool generated = true;
    /**
     * A Java program instead of a CMake target: its main class ("demo.App") and the JDT LS project it's in. It runs on
     * the classpath JDT LS works out, after JDT LS has compiled it
     */
    std::string mainClass;
    std::string javaProject;
    /**
     * A JVM program's language: "kotlin" for a Kotlin main class (found by CodeMan, run through kotlin-lsp), empty for
     * a Java one (found by JDT LS)
     */
    std::string language;

    /** A JVM program (Java or Kotlin), not a CMake target */
    bool java() const { return !mainClass.empty(); }
    bool kotlin() const { return language == "kotlin"; }

    bool operator==(const RunConfiguration&) const = default;
    nlohmann::json toJson() const;
    static RunConfiguration fromJson(const nlohmann::json& json);
};

/** [text] split into arguments the way a POSIX shell would, without expanding anything */
std::vector<std::string> splitArguments(std::string_view text);

/** "A=1;B=two" or one per line, into (name, value) pairs; entries without a name are skipped */
std::vector<std::pair<std::string, std::string>> parseEnvironment(std::string_view text);

/**
 * Brings [configs] up to date with [model]'s targets: a generated configuration for each executable that has none,
 * in target order; generated ones whose target is gone are dropped. The user's own are kept
 */
void syncRunConfigurations(std::vector<RunConfiguration>& configs, const CMakeModel& model);

/** A class with a main method, as JDT LS (java-debug) lists them, or as found in a Kotlin file */
struct JavaMainClass {
    std::string mainClass;
    std::string projectName;
    std::filesystem::path file;
};

/**
 * Brings [configs] up to date with the Java main classes: a generated configuration for each that has none (named
 * by its simple name, "App"), and generated ones whose class is gone dropped. The user's own are kept. Only
 * configurations of [language] ("" for Java, "kotlin") are touched, and new ones are of it
 */
void syncJavaConfigurations(std::vector<RunConfiguration>& configs, const std::vector<JavaMainClass>& mains,
                            const std::string& language = {});

/** The folder [config] runs in: its working folder, or [executable]'s */
std::filesystem::path runWorkingDir(const RunConfiguration& config, const std::filesystem::path& projectRoot,
                                    const std::filesystem::path& executable);

} // namespace cm
