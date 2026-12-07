#include "project/BuildOutput.hpp"
#include "project/CMake.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;
using Severity = cm::BuildProblem::Severity;

TEST_CASE("GCC and Clang messages, with relative paths from the build folder")
{
    const fs::path build = fs::path("/work/app/cmake-build-debug");
    cm::BuildOutputParser parser(build);
    auto p = parser.line("../src/main.cpp:3:5: error: 'x' was not declared in this scope");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main.cpp"));
    CHECK(p->line == 3);
    CHECK(p->column == 5);
    CHECK(p->severity == Severity::Error);
    CHECK(p->message == "'x' was not declared in this scope");

    p = parser.line("/work/app/src/a.h:10: warning: unused parameter 'y' [-Wunused-parameter]");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/a.h"));
    CHECK(p->line == 10);
    CHECK(p->column == 0);
    CHECK(p->severity == Severity::Warning);

    p = parser.line("/work/app/src/a.h:2:1: note: declared here");
    REQUIRE(p);
    CHECK(p->severity == Severity::Note);
    p = parser.line("/work/app/src/a.cpp:1:10: fatal error: 'nope.h' file not found");
    REQUIRE(p);
    CHECK(p->severity == Severity::Error);

    // Color codes, as Ninja's compilers may print them
    p = parser.line("\x1b[1m/work/app/src/a.cpp:4:2: \x1b[0m\x1b[0;1;31merror: \x1b[0mexpected ';'\x1b[0m");
    REQUIRE(p);
    CHECK(p->line == 4);
    CHECK(p->message == "expected ';'");

    CHECK_FALSE(parser.line("[1/2] Building CXX object CMakeFiles/demo.dir/src/main.cpp.o"));
    CHECK_FALSE(parser.line("In file included from /work/app/src/main.cpp:1:"));
    CHECK_FALSE(parser.line("    3 |     x = 1;"));
    CHECK_FALSE(parser.line("FAILED: CMakeFiles/demo.dir/src/main.cpp.o"));
}

TEST_CASE("MSVC messages")
{
    cm::BuildOutputParser parser("C:/build");
    auto p = parser.line(R"(C:\src\main.cpp(3,5): error C2065: 'x': undeclared identifier)");
    REQUIRE(p);
    CHECK(p->line == 3);
    CHECK(p->column == 5);
    CHECK(p->code == "C2065");
    CHECK(p->message == "'x': undeclared identifier");
    CHECK(p->severity == Severity::Error);

    p = parser.line("12>main.cpp(7): warning C4100: 'argc': unreferenced formal parameter");
    REQUIRE(p);
    CHECK(p->line == 7);
    CHECK(p->severity == Severity::Warning);
    CHECK(p->file.filename() == "main.cpp");

    p = parser.line("main.obj : error LNK2019: unresolved external symbol f referenced in function main");
    REQUIRE(p);
    CHECK(p->file.empty());
    CHECK(p->code == "LNK2019");
}

TEST_CASE("linker errors")
{
    cm::BuildOutputParser parser("/b");
    CHECK_FALSE(parser.line("/usr/bin/ld: CMakeFiles/demo.dir/main.cpp.o: in function `main':"));
    auto p = parser.line("/work/main.cpp:(.text+0x9): undefined reference to `f()'");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/main.cpp"));
    CHECK(p->line == 0);
    CHECK(p->message == "undefined reference to `f()'");
    p = parser.line("collect2: error: ld returned 1 exit status");
    REQUIRE(p);
    CHECK(p->file.empty());
    CHECK(p->severity == Severity::Error);
    p = parser.line("/usr/bin/ld: warning: something odd");
    REQUIRE(p);
    CHECK(p->severity == Severity::Warning);
}

TEST_CASE("make's directories")
{
    cm::BuildOutputParser parser("/b");
    CHECK_FALSE(parser.line("make[2]: Entering directory '/b/sub'"));
    auto p = parser.line("x.cpp:1:1: error: e");
    REQUIRE(p);
    CHECK(p->file == fs::path("/b/sub/x.cpp"));
    CHECK_FALSE(parser.line("make[2]: Leaving directory '/b/sub'"));
    p = parser.line("x.cpp:1:1: error: e");
    REQUIRE(p);
    CHECK(p->file == fs::path("/b/x.cpp"));
}

TEST_CASE("the build command")
{
    using A = cm::BuildAction;
    CHECK(cm::cmakeBuildCommand("cmake", "/b", "", A::Build) == std::vector<std::string>{"cmake", "--build", "/b"});
    CHECK(cm::cmakeBuildCommand("cmake", "/b", "demo", A::Build, "Ninja", "Debug") ==
          std::vector<std::string>{"cmake", "--build", "/b", "--target", "demo"});
    CHECK(cm::cmakeBuildCommand("cmake", "/b", "demo", A::Rebuild, "Ninja Multi-Config", "Release") ==
          std::vector<std::string>{"cmake", "--build", "/b", "--config", "Release", "--target", "demo", "--clean-first"});
    CHECK(cm::cmakeBuildCommand("cmake", "/b", "demo", A::Clean) ==
          std::vector<std::string>{"cmake", "--build", "/b", "--target", "clean"});
    CHECK(cm::isMultiConfigGenerator("Visual Studio 17 2022"));
    CHECK_FALSE(cm::isMultiConfigGenerator("Unix Makefiles"));
}

#ifndef _WIN32
#include "core/Process.hpp"

#include <chrono>

TEST_CASE("terminating a process tree ends what it started, so its output closes")
{
    // The shell's child sleeps with the output pipe open: killing only the shell would leave read() waiting on it
    auto process = cm::Process::start({"sh", "-c", "sleep 30 & echo started; wait"}, {}, true, true);
    REQUIRE(process);
    char buffer[64];
    CHECK(process->read(buffer, sizeof buffer) > 0);
    const auto start = std::chrono::steady_clock::now();
    process->terminate();
    while (process->read(buffer, sizeof buffer) > 0) {
    }
    process->wait();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}
#endif

TEST_CASE("places in a program's output")
{
    auto p = cm::parseFileReference("/w/src/a.cpp:12: check failed", "/run");
    REQUIRE(p);
    CHECK(p->file == fs::path("/w/src/a.cpp"));
    CHECK(p->line == 12);
    CHECK(p->severity == Severity::Error);
    p = cm::parseFileReference("tests/t.cpp(40): note: here", "/w");
    REQUIRE(p);
    CHECK(p->file == fs::path("/w/tests/t.cpp"));
    CHECK(p->line == 40);
    CHECK(p->severity == Severity::Note);
    p = cm::parseFileReference("  x.h:3:9: WARNING something", "/w");
    REQUIRE(p);
    CHECK(p->column == 9);
    CHECK(p->severity == Severity::Warning);
    CHECK_FALSE(cm::parseFileReference("error: 3: bad", "/w"));
    CHECK_FALSE(cm::parseFileReference("Took 12:30 minutes", "/w"));
    CHECK_FALSE(cm::parseFileReference("http://example.com:80/x", "/w"));
}

TEST_CASE("Java and Kotlin compilers, through Gradle and Maven")
{
    cm::BuildOutputParser parser("/work/app");
    // javac, as Gradle shows it
    auto p = parser.line("/work/app/src/main/java/demo/App.java:12: error: cannot find symbol");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main/java/demo/App.java"));
    CHECK(p->line == 12);
    CHECK(p->severity == Severity::Error);
    CHECK(p->message == "cannot find symbol");
    p = parser.line("src/main/java/demo/App.java:3: warning: [deprecation] f() in A has been deprecated");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main/java/demo/App.java"));
    CHECK(p->severity == Severity::Warning);
    CHECK_FALSE(parser.line("Note: Some input files use unchecked or unsafe operations."));

    // Maven's compiler plugin
    p = parser.line("[ERROR] /work/app/src/main/java/demo/App.java:[12,5] cannot find symbol");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main/java/demo/App.java"));
    CHECK(p->line == 12);
    CHECK(p->column == 5);
    CHECK(p->severity == Severity::Error);
    CHECK(p->message == "cannot find symbol");
    p = parser.line("\x1b[1;33m[WARNING]\x1b[m /work/app/src/A.java:[4,9] unchecked call");
    REQUIRE(p);
    CHECK(p->severity == Severity::Warning);
    CHECK(p->line == 4);
    CHECK_FALSE(parser.line("[ERROR] Failed to execute goal org.apache.maven.plugins:maven-compiler-plugin:3.13.0:compile"));
    CHECK_FALSE(parser.line("[INFO] BUILD FAILURE"));
    // Kotlin's Maven plugin
    p = parser.line("[ERROR] /work/app/src/main/kotlin/App.kt: (7, 13) Unresolved reference: x");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main/kotlin/App.kt"));
    CHECK(p->line == 7);
    CHECK(p->column == 13);

    // Kotlin through Gradle, new and old
    p = parser.line("e: file:///work/app/src/main/kotlin/App.kt:7:13 Unresolved reference 'x'.");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/src/main/kotlin/App.kt"));
    CHECK(p->line == 7);
    CHECK(p->column == 13);
    CHECK(p->severity == Severity::Error);
    CHECK(p->message == "Unresolved reference 'x'.");
    p = parser.line("w: /work/app/build.gradle.kts: (3, 1): 'jcenter()' is deprecated");
    REQUIRE(p);
    CHECK(p->file == fs::path("/work/app/build.gradle.kts"));
    CHECK(p->severity == Severity::Warning);
    CHECK(p->line == 3);
}
