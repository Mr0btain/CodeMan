#include "TempDir.hpp"

#include "project/JavaProject.hpp"
#include "project/Jdks.hpp"

#include <doctest/doctest.h>

#include <fstream>

using namespace cm;
namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
const char* const exe = ".exe";
#else
const char* const exe = "";
#endif

void write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

/** A JDK's folder: bin/java, javac if [compiler], and a release file */
void makeJdk(const fs::path& home, const std::string& version, const std::string& vendor, bool compiler = true)
{
    write(home / "bin" / (std::string("java") + exe), "");
    if (compiler)
        write(home / "bin" / (std::string("javac") + exe), "");
    if (!version.empty())
        write(home / "release", "IMPLEMENTOR=\"" + vendor + "\"\nJAVA_VERSION=\"" + version + "\"\nOS_NAME=\"Linux\"\n");
}

} // namespace

TEST_CASE("Java versions")
{
    CHECK(javaFeature("21.0.2") == 21);
    CHECK(javaFeature("1.8.0_402") == 8);
    CHECK(javaFeature("17") == 17);
    CHECK(javaFeature("25-ea") == 25);
    CHECK(javaFeature("") == 0);
    CHECK(javaFeature("x") == 0);
}

TEST_CASE("reading a JDK")
{
    TempDir dir;
    makeJdk(dir.path / "temurin-21", "21.0.2", "Eclipse Adoptium");
    const auto jdk = readJdk(dir.path / "temurin-21", "System");
    REQUIRE(jdk);
    CHECK(jdk->version == "21.0.2");
    CHECK(jdk->feature == 21);
    CHECK(jdk->vendor == "Eclipse Adoptium");
    CHECK(jdk->compiler);
    CHECK(jdk->name() == "Eclipse Adoptium 21.0.2");
    CHECK(jdk->java() == dir.path / "temurin-21" / "bin" / (std::string("java") + exe));
    makeJdk(dir.path / "oracle-8", "1.8.0_402", "Oracle Corporation", false);
    const auto old = readJdk(dir.path / "oracle-8");
    REQUIRE(old);
    CHECK(old->feature == 8);
    CHECK(old->vendor == "Oracle");
    CHECK_FALSE(old->compiler);
    // No release file: still a JDK, named by its folder
    makeJdk(dir.path / "mystery", "", "");
    CHECK(readJdk(dir.path / "mystery")->name() == "mystery");
    CHECK_FALSE(readJdk(dir.path / "nothing"));
}

TEST_CASE("finding JDKs")
{
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    makeJdk(root / "jvm/temurin-17", "17.0.9", "Eclipse Adoptium");
    makeJdk(root / "jvm/runtime-21", "21.0.1", "Ubuntu", false);
    makeJdk(root / "home/.jdks/corretto-21", "21.0.3", "Amazon.com Inc.");
    makeJdk(root / "home/.sdkman/candidates/java/11.0.20-tem", "11.0.20", "Eclipse Adoptium");
    // A macOS bundle
    makeJdk(root / "mac/zulu-22.jdk/Contents/Home", "22", "Azul Systems, Inc.");
    // Not a JDK
    fs::create_directories(root / "jvm/empty");
#ifndef _WIN32
    // A link to one already found
    fs::create_directory_symlink(root / "jvm/temurin-17", root / "jvm/default-java");
#endif
    JdkSearch search;
    search.userHome = root / "home";
    search.javaHome = (root / "jvm/temurin-17").string();
    search.roots = {{root / "jvm", "System"}, {root / "home/.jdks", "IntelliJ"},
                    {root / "home/.sdkman/candidates/java", "SDKMAN!"}, {root / "mac", "System"}};
    const auto jdks = findJdks(search);
    REQUIRE(jdks.size() == 5);
    // Newest first; a full JDK before a runtime of the same release
    CHECK(jdks[0].feature == 22);
    CHECK(jdks[1].home == root / "home/.jdks/corretto-21");
    CHECK(jdks[1].source == "IntelliJ");
    CHECK(jdks[2].home == root / "jvm/runtime-21");
    CHECK(jdks[3].source == "JAVA_HOME");
    CHECK(jdks[4].source == "SDKMAN!");

    // JAVA_HOME's, if it's a JDK
    CHECK(pickJdk(jdks)->home == root / "jvm/temurin-17");
    // Unless it's too old for what's asked
    CHECK(pickJdk(jdks, {}, 21)->feature == 22);
    // A chosen one wins
    CHECK(pickJdk(jdks, root / "jvm/runtime-21", 25)->home == root / "jvm/runtime-21");
    CHECK(pickJdk(jdks, {}, 30) == nullptr);
    // Without JAVA_HOME, the newest full JDK
    search.javaHome.clear();
    const auto again = findJdks(search);
    CHECK(pickJdk(again)->feature == 22);
}

TEST_CASE("a Java file's package, and the project's source folders")
{
    CHECK(javaPackageOf("package com.example.app;\nclass A {}") == "com.example.app");
    CHECK(javaPackageOf("/* licence */\n// note\n@Deprecated\npackage  a . b ;") == "a.b");
    CHECK(javaPackageOf("@Annotation(value = \"x\")\npackage p;") == "p");
    CHECK(javaPackageOf("class A {}") == "");
    CHECK(javaPackageOf("packaged x;") == "");
    CHECK(javaPackageOf("package a.b") == ""); // unfinished

    TempDir dir;
    const fs::path root = dir.path;
    write(root / "app/src/main/java/com/x/A.java", "package com.x;\n");
    write(root / "app/src/main/java/com/x/y/B.java", "package com.x.y;\n");
    write(root / "app/src/test/java/com/x/ATest.java", "package com.x;\n");
    write(root / "scratch/Main.java", "class Main {}\n");
    write(root / "odd/place/C.java", "package elsewhere;\n");
    write(root / "Top.java", "class Top {}\n");
    write(root / "notes.txt", "package nope;\n");
    const std::vector<std::string> files = {"app/src/main/java/com/x/A.java", "app/src/main/java/com/x/y/B.java",
                                            "app/src/test/java/com/x/ATest.java", "scratch/Main.java",
                                            "odd/place/C.java", "Top.java", "notes.txt"};
    CHECK(javaSourceFolders(root, files) ==
          std::vector<std::string>{".", "app/src/main/java", "app/src/test/java", "odd/place", "scratch"});
    CHECK(isJavaBuildProject(root) == false);
    write(root / "build.gradle.kts", "");
    CHECK(isJavaBuildProject(root));
}
