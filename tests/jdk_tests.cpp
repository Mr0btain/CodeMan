#include "TempDir.hpp"

#include "project/JUnit.hpp"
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

TEST_CASE("a Kotlin file's main class")
{
    const fs::path main = "src/main/kotlin/demo/Main.kt";
    CHECK(kotlinMainClass("package demo\n\nfun main() {\n}\n", main) == "demo.MainKt");
    CHECK(kotlinMainClass("package demo;\nfun main(args: Array<String>) = println(args)\n", main) == "demo.MainKt");
    CHECK(kotlinMainClass("fun main(vararg args: String) {}\n", "tools/app-cli.kt") == "App_cliKt");
    CHECK(kotlinMainClass("suspend fun main() {}\n", "x.kt") == "XKt");
    CHECK(kotlinMainClass("public fun main(args : Array<out String>) {}\n", "x.kt") == "XKt");
    // @file:JvmName names the class
    CHECK(kotlinMainClass("@file:JvmName(\"Launcher\")\npackage a.b\n\nfun main() {}\n", main) == "a.b.Launcher");
    // Not a main: inside a class or object (indented), other parameters, commented out, another name
    CHECK(kotlinMainClass("package demo\nobject App {\n    fun main() {}\n}\n", main) == "");
    CHECK(kotlinMainClass("fun main(x: Int) {}\n", main) == "");
    CHECK(kotlinMainClass("/*\nfun main() {}\n*/\n", main) == "");
    CHECK(kotlinMainClass("fun mainly() {}\nfun main2() {}\n", main) == "");
    CHECK(kotlinMainClass("", main) == "");

    CHECK(hasKotlinSources({"src/main/kotlin/demo/Main.kt", "build.gradle.kts"}));
    CHECK_FALSE(hasKotlinSources({"build.gradle.kts", "settings.gradle.kts", "src/main/java/A.java"}));
    CHECK_FALSE(hasKotlinSources({"build/generated/X.kt", "app/build/tmp/Y.kt"}));

    // The init script for JDT LS: Kotlin's class folders, for projects with the Kotlin JVM plugin
    const std::string_view script = gradleKotlinClassesScript();
    CHECK(script.find("org.jetbrains.kotlin.jvm") != std::string_view::npos);
    CHECK(script.find("classes/kotlin/") != std::string_view::npos);
}

TEST_CASE("Gradle and Maven builds, read from their files")
{
    const fs::path root = "/work/app";
    const auto gradle = parseGradleSettings("rootProject.name = \"demo\"\n"
                                            "// include(\"commented\")\n"
                                            "include(\"app\", \"libs:core\")\n"
                                            "include 'tools'\n"
                                            "includeBuild(\"build-logic\")\n"
                                            "project(':tools').projectDir = file('scripts/tools')\n",
                                            root);
    REQUIRE(gradle.size() == 3);
    CHECK(gradle[0].name == "app");
    CHECK(gradle[0].folder == fs::path("/work/app/app"));
    CHECK(gradle[1].name == "libs:core");
    CHECK(gradle[1].folder == fs::path("/work/app/libs/core"));
    CHECK(gradle[2].name == "tools");
    CHECK(gradle[2].folder == fs::path("/work/app/scripts/tools"));

    const auto maven = parsePomModules("<project><!-- <modules><module>old</module></modules> -->\n"
                                       "<modules>\n  <module>core</module>\n  <module> web </module>\n</modules></project>",
                                       root);
    REQUIRE(maven.size() == 2);
    CHECK(maven[1].name == "web");
    CHECK(maven[1].folder == fs::path("/work/app/web"));

    CHECK(parseJavaRelease("<properties><maven.compiler.release>21</maven.compiler.release></properties>", true) == 21);
    CHECK(parseJavaRelease("<properties><java.version>1.8</java.version></properties>", true) == 8);
    CHECK(parseJavaRelease("<source>${java.version}</source><java.version>17</java.version>", true) == 17);
    CHECK(parseJavaRelease("java { toolchain { languageVersion = JavaLanguageVersion.of(21) } }", false) == 21);
    CHECK(parseJavaRelease("sourceCompatibility = JavaVersion.VERSION_11", false) == 11);
    CHECK(parseJavaRelease("sourceCompatibility = '1.8'", false) == 8);
    CHECK(parseJavaRelease("kotlin { jvmToolchain(17) }", false) == 17);
    CHECK(parseJavaRelease("plugins { java }", false) == 0);
}

TEST_CASE("Gradle's task list")
{
    const std::string output = "\n> Task :tasks\n\n"
                               "------------------------------------------------------------\n"
                               "Tasks runnable from root project 'demo'\n"
                               "------------------------------------------------------------\n\n"
                               "Application tasks\n"
                               "-----------------\n"
                               "run - Runs this project as a JVM application\n\n"
                               "Build tasks\n"
                               "-----------\n"
                               "assemble - Assembles the outputs of this project.\n"
                               "build - Assembles and tests this project.\r\n"
                               "app:compileJava - Compiles main Java source.\n\n"
                               "Other tasks\n"
                               "-----------\n"
                               "prepareKotlinBuildScriptModel\n\n"
                               "To see all tasks and more detail, run gradle tasks --all\n\n"
                               "BUILD SUCCESSFUL in 1s\n";
    const auto tasks = parseGradleTasks(output);
    REQUIRE(tasks.size() == 5);
    CHECK(tasks[0].name == "run");
    CHECK(tasks[0].group == "Application tasks");
    CHECK(tasks[0].description == "Runs this project as a JVM application");
    CHECK(tasks[2].name == "build");
    CHECK(tasks[2].description == "Assembles and tests this project.");
    CHECK(tasks[3].name == "app:compileJava");
    CHECK(tasks[4].name == "prepareKotlinBuildScriptModel");
    CHECK(tasks[4].group == "Other tasks");
}

TEST_CASE("detecting a build, and its commands")
{
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    CHECK(detectJavaBuild(root).kind == JavaBuildKind::None);
    write(root / "pom.xml", "<project><properties><maven.compiler.release>17</maven.compiler.release></properties>"
                            "<modules><module>core</module></modules></project>");
    auto build = detectJavaBuild(root);
    CHECK(build.kind == JavaBuildKind::Maven);
    CHECK(build.name() == "Maven");
    CHECK(build.wrapper.empty());
    CHECK(build.javaRelease == 17);
    REQUIRE(build.modules.size() == 1);
    CHECK(javaBuildCommand(build, "mvn", {"clean", "package"}) == std::vector<std::string>{"mvn", "-B", "-ntp", "clean", "package"});
    CHECK(javaBuildCommand(build, "mvn", {"test"}, "core") ==
          std::vector<std::string>{"mvn", "-B", "-ntp", "test", "-pl", "core", "-am"});

    // Gradle wins when both are there; the wrapper is found
    write(root / "settings.gradle.kts", "include(\"app\")\n");
    write(root / "app/build.gradle.kts", "java { toolchain { languageVersion.set(JavaLanguageVersion.of(21)) } }\n");
#ifdef _WIN32
    write(root / "gradlew.bat", "");
#else
    write(root / "gradlew", "");
#endif
    build = detectJavaBuild(root);
    CHECK(build.kind == JavaBuildKind::Gradle);
    CHECK_FALSE(build.wrapper.empty());
    CHECK(build.javaRelease == 21);
    REQUIRE(build.modules.size() == 1);
    CHECK(javaBuildCommand(build, "./gradlew", {"build"}) == std::vector<std::string>{"./gradlew", "--console=plain", "build"});
    CHECK(javaBuildCommand(build, "./gradlew", {"test"}, "app") ==
          std::vector<std::string>{"./gradlew", "--console=plain", ":app:test"});
    // An Eclipse project file counts as a build JDT LS would read
    TempDir other;
    write(other.path / ".classpath", "<classpath/>");
    CHECK(isJavaBuildProject(other.path));
}

TEST_CASE("JUnit's XML reports")
{
    const std::string gradle = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<testsuite name="demo.GreeterTest" tests="3" skipped="1" failures="1" errors="0" time="0.05">
  <properties/>
  <testcase name="greetsOne()" classname="demo.GreeterTest" time="0.012"/>
  <testcase name="greetsTwo()" classname="demo.GreeterTest" time="0.02">
    <failure message="expected: &lt;Hello, A, B&gt; but was: &lt;Hello, A&gt;" type="org.opentest4j.AssertionFailedError">org.opentest4j.AssertionFailedError: expected: &lt;Hello, A, B&gt;
	at demo.GreeterTest.greetsTwo(GreeterTest.java:14)
</failure>
  </testcase>
  <testcase name="later()" classname="demo.GreeterTest" time="0.0">
    <skipped/>
  </testcase>
  <system-out><![CDATA[printed <out>
]]></system-out>
</testsuite>)xml";
    const auto cases = parseJUnitXml(gradle);
    REQUIRE(cases.size() == 3);
    CHECK(cases[0].className == "demo.GreeterTest");
    CHECK(cases[0].name == "greetsOne()");
    CHECK(cases[0].status == JUnitCase::Status::Passed);
    CHECK(cases[0].seconds == doctest::Approx(0.012));
    CHECK(cases[1].status == JUnitCase::Status::Failed);
    CHECK(cases[1].message == "expected: <Hello, A, B> but was: <Hello, A>");
    CHECK(cases[1].output.find("GreeterTest.java:14") != std::string::npos);
    CHECK(cases[2].status == JUnitCase::Status::Skipped);
    CHECK(javaTestFilter(cases[1], false) == "demo.GreeterTest.greetsTwo");
    CHECK(javaTestFilter(cases[1], true) == "demo.GreeterTest#greetsTwo");

    // Surefire: an error, and a case's own output
    const auto surefire = parseJUnitXml(R"xml(<testsuite name="a.B"><testcase name="c" classname="a.B" time="1.5"><error message="boom" type="java.lang.IllegalStateException"><![CDATA[java.lang.IllegalStateException: boom]]></error><system-out>line &amp; more</system-out></testcase><testcases/></testsuite>)xml");
    REQUIRE(surefire.size() == 1);
    CHECK(surefire[0].status == JUnitCase::Status::Failed);
    CHECK(surefire[0].message == "boom");
    CHECK(surefire[0].output == "java.lang.IllegalStateException: boom\nline & more");
    CHECK(parseJUnitXml("<testsuite/>").empty());
    // Gradle's message starts with the exception's class
    const auto prefixed = parseJUnitXml(R"xml(<testcase name="t" classname="a.B"><failure message="org.opentest4j.AssertionFailedError: expected: &lt;1&gt;"/></testcase>)xml");
    REQUIRE(prefixed.size() == 1);
    CHECK(prefixed[0].message == "expected: <1>");
    CHECK(parseJUnitXml("not xml at all").empty());

    // Where they're found: build/test-results and target/surefire-reports, in modules too
    TempDir dir;
    const fs::path root = dir.path;
    write(root / "build/test-results/test/TEST-a.A.xml", "<testsuite/>");
    write(root / "app/build/test-results/test/TEST-b.B.xml", "<testsuite/>");
    write(root / "core/target/surefire-reports/TEST-c.C.xml", "<testsuite/>");
    write(root / "core/target/surefire-reports/c.C.txt", "not a report");
    write(root / "src/build/test-results/TEST-not.xml", "<testsuite/>");
    const auto reports = findJUnitReports(root);
    REQUIRE(reports.size() == 3);
    CHECK(reports[0].filename() == "TEST-b.B.xml");
}
