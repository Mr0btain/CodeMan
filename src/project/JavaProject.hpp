#pragma once

// What CodeMan knows of a Java project without running its build: whether it has a Gradle or Maven build, and where
// its source folders are, from the package each .java file declares.

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

/**
 * A build JDT LS would read at [root]: Gradle or Maven (pom.xml, build.gradle(.kts), settings.gradle(.kts)), or an
 * Eclipse project (.project, .classpath, .factorypath)
 */
bool isJavaBuildProject(const std::filesystem::path& root);

/** The package a Java file declares ("com.example.app"), from its text; empty for the default package */
std::string javaPackageOf(std::string_view text);

/**
 * The source folders of the .java files among [files] (relative to [root], with forward slashes): each file's
 * folder less its package's ("src/main/java" for src/main/java/com/x/A.java in package com.x), or its own folder
 * when the two don't agree. Relative, sorted, each once. Reads the start of at most [limit] files
 */
std::vector<std::string> javaSourceFolders(const std::filesystem::path& root, const std::vector<std::string>& files,
                                           std::size_t limit = 5000);

/**
 * The class a Kotlin file's top-level main function compiles into ("demo.MainKt" for demo/Main.kt; its
 * @file:JvmName if it gives one), or empty when [text] has none. A main takes no parameters or an Array<String>
 * (vararg too); one inside a class or object isn't top-level, so isn't found
 */
std::string kotlinMainClass(std::string_view text, const std::filesystem::path& file);

/** [files] (relative, forward slashes) have Kotlin sources: a .kt file outside build output (not .kts) */
bool hasKotlinSources(const std::vector<std::string>& files);

/**
 * A Gradle init script that puts the Kotlin compiler's class folders (build/classes/kotlin/<set>) on the Eclipse
 * classpath of each project with the Kotlin JVM plugin, so that JDT LS, which imports Gradle builds through that
 * model and can't read Kotlin, resolves Java code's uses of Kotlin classes once they're compiled
 */
std::string_view gradleKotlinClassesScript();

enum class JavaBuildKind { None, Gradle, Maven };

struct JavaModule {
    /** As the build names it: "app", "libs:core" (Gradle), or the module's folder (Maven) */
    std::string name;
    std::filesystem::path folder;
};

/** A Gradle or Maven build, as its files say, without running it */
struct JavaBuild {
    JavaBuildKind kind = JavaBuildKind::None;
    std::filesystem::path root;
    /** The project's own launcher: gradlew or mvnw (.bat/.cmd on Windows); empty if it has none */
    std::filesystem::path wrapper;
    /** Its subprojects or modules, in the order the build lists them */
    std::vector<JavaModule> modules;
    /**
     * The Java release it asks for: Maven's maven.compiler.release (or .source, .target, java.version), Gradle's
     * toolchain languageVersion or sourceCompatibility; 0 if it doesn't say
     */
    int javaRelease = 0;

    /** "Gradle", "Maven", or empty */
    std::string name() const;
};

/** The build at [root]: Gradle's files win over Maven's when both are there */
JavaBuild detectJavaBuild(const std::filesystem::path& root);

/** settings.gradle(.kts)'s include("app", "libs:core") and include 'x', with project(':x').projectDir set too */
std::vector<JavaModule> parseGradleSettings(std::string_view text, const std::filesystem::path& root);
/** pom.xml's <modules><module>core</module></modules> */
std::vector<JavaModule> parsePomModules(std::string_view text, const std::filesystem::path& root);
/** The Java release a build file asks for (see JavaBuild::javaRelease), [maven] for a pom.xml */
int parseJavaRelease(std::string_view text, bool maven);

struct GradleTask {
    /** "build", or "app:test" in a subproject */
    std::string name;
    /** "Build tasks" */
    std::string group;
    std::string description;
};

/** `gradle tasks --all --console=plain` output: each task, by group, in its order */
std::vector<GradleTask> parseGradleTasks(std::string_view output);

/** Maven's default lifecycle phases worth running from a list, and clean */
const std::vector<std::string>& mavenPhases();

/**
 * The command that runs [goals] (Gradle tasks, Maven phases) with [program] (the wrapper, gradle or mvn), in
 * [module] (empty: the whole build). Plain output, no prompts
 */
std::vector<std::string> javaBuildCommand(const JavaBuild& build, const std::string& program,
                                          const std::vector<std::string>& goals, const std::string& module = {});

} // namespace cm
