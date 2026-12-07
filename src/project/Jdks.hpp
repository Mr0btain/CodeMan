#pragma once

// The JDKs on this machine, found where they're usually installed: JAVA_HOME, the java on PATH, the system's JVM
// folders (/usr/lib/jvm, /Library/Java/JavaVirtualMachines, C:/Program Files/<vendor>), and the folders of SDKMAN!,
// IntelliJ (~/.jdks), Gradle's toolchains (~/.gradle/jdks), asdf and mise. A JDK is a folder with bin/java; its
// version and vendor come from its `release` file, so nothing is run to find them. One without javac is a runtime
// (a JRE): it runs programs and language servers, but can't compile.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cm {

struct Jdk {
    /** The folder with bin/ and release in it */
    std::filesystem::path home;
    /** "21.0.2", from release's JAVA_VERSION; empty if it has none */
    std::string version;
    /** The feature release: 21, or 8 for "1.8.0_402"; 0 if unknown */
    int feature = 0;
    /** release's IMPLEMENTOR ("Eclipse Adoptium"), shortened where it's long; may be empty */
    std::string vendor;
    /** It has javac: a JDK, not only a runtime */
    bool compiler = false;
    /** Where it was found: "JAVA_HOME", "PATH", "System", "SDKMAN!", "IntelliJ", "Gradle", "asdf", "mise" */
    std::string source;

    /** "Eclipse Adoptium 21.0.2", or the folder's name when there's no release file */
    std::string name() const;
    /** bin/java (java.exe on Windows) */
    std::filesystem::path java() const;
};

/** [home] as a JDK, if it has bin/java; [source] says where it was found */
std::optional<Jdk> readJdk(const std::filesystem::path& home, const std::string& source = {});

/** The feature release in a Java version string: "21.0.2" -> 21, "1.8.0_402" -> 8, "17" -> 17; 0 if none */
int javaFeature(const std::string& version);

/** What findJdks looks at, so tests can point it elsewhere */
struct JdkSearch {
    /** JAVA_HOME */
    std::string javaHome;
    /** The java on PATH, resolved through its links (empty: none) */
    std::filesystem::path pathJava;
    /** The user's home folder */
    std::filesystem::path userHome;
    /** Folders whose subfolders are JDKs, with where they're from */
    std::vector<std::pair<std::filesystem::path, std::string>> roots;

    /** This machine's: the environment and the platform's usual places */
    static JdkSearch system();
};

/** Every JDK found, each once (by its real folder), the newest first; full JDKs before runtimes of the same release */
std::vector<Jdk> findJdks(const JdkSearch& search = JdkSearch::system());

/**
 * The JDK to use: [chosen] if it's one of [jdks]; else JAVA_HOME's, if it's a full JDK at least [minimum] (0: any);
 * else the newest full JDK at least [minimum]; else the newest runtime at least [minimum]. Null if none will do
 */
const Jdk* pickJdk(const std::vector<Jdk>& jdks, const std::filesystem::path& chosen = {}, int minimum = 0);

} // namespace cm
