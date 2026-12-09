#pragma once

// New projects: a hello-world that builds, runs and has a test, for each language CodeMan supports. C++ with CMake
// (a CTest test), Java with Gradle or Maven, and Kotlin with Gradle (both JUnit). The files are written here; a
// Gradle or Maven wrapper is made afterwards by running the build tool (newProjectWrapperCommand), when there's one.

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

enum class NewProjectLanguage { Cpp, Java, Kotlin };
enum class NewProjectBuild { CMake, Gradle, Maven };

/** The versions the templates pin: what they were written and tried with */
namespace templateVersions {
inline constexpr const char* gradle = "9.9.3";
inline constexpr const char* kotlin = "2.5.0";
inline constexpr const char* junit = "6.1.3";
inline constexpr const char* surefire = "3.6.1";
inline constexpr const char* mavenWrapper = "3.3.4";
inline constexpr const char* maven = "3.9.16";
} // namespace templateVersions

struct NewProject {
    NewProjectLanguage language = NewProjectLanguage::Cpp;
    /** CMake for C++, Gradle for Kotlin; Gradle or Maven for Java */
    NewProjectBuild build = NewProjectBuild::CMake;
    /** The project's name, and its folder's: letters, digits, '-', '_' and '.' */
    std::string name;
    /** Where its folder goes */
    std::filesystem::path location;
    /** The JVM package (and Maven group): "com.example" */
    std::string package = "com.example";
    /** The Java release the code is compiled for: the JDK's feature release (17 or newer) */
    int javaRelease = 21;

    std::filesystem::path folder() const { return location / name; }
};

struct NewProjectFile {
    /** Relative, with forward slashes */
    std::string path;
    std::string text;
    bool executable = false;
};

/** The build tools [language] can use: {CMake}, {Gradle, Maven}, {Gradle} */
std::vector<NewProjectBuild> buildsFor(NewProjectLanguage language);
const char* languageName(NewProjectLanguage language);
const char* buildName(NewProjectBuild build);

/** What's wrong with [project], one sentence for the field it's about; empty if nothing */
std::string checkProjectName(const std::string& name);
std::string checkPackage(const std::string& package);
/** Everything: the name, the package (for Java and Kotlin), the build for the language, and a folder that's free */
std::string checkNewProject(const NewProject& project);

/** The files [project] starts with */
std::vector<NewProjectFile> newProjectFiles(const NewProject& project);

/**
 * Writes [project]'s files into its folder (made; it must not exist, or be empty). False with [error] if it
 * couldn't, leaving nothing behind it made. The file to open first goes in [mainFile]
 */
bool createProject(const NewProject& project, std::string& error, std::filesystem::path* mainFile = nullptr);

/**
 * The command that adds the build's wrapper (gradlew, mvnw) when run in the new project's folder with [program]
 * (gradle or mvn); empty for CMake
 */
std::vector<std::string> newProjectWrapperCommand(const NewProject& project, const std::string& program);

} // namespace cm
