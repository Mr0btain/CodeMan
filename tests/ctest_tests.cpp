#include "project/CTest.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;
using Args = std::vector<std::string>;

TEST_CASE("ctest's test list")
{
    const auto list = cm::parseCTestJson(R"({
      "backtraceGraph": { "commands": ["add_test"], "files": ["/p/CMakeLists.txt", "/p/tests/CMakeLists.txt"],
        "nodes": [ {"file": 0}, {"command": 0, "file": 1, "line": 5, "parent": 0} ] },
      "kind": "ctestInfo",
      "tests": [
        { "backtrace": 1, "command": ["/p/b/t", "pass"], "name": "pass",
          "properties": [ {"name": "WORKING_DIRECTORY", "value": "/p/b"}, {"name": "LABELS", "value": ["slow", "x"]} ] },
        { "name": "off", "command": ["/p/b/t"], "properties": [ {"name": "DISABLED", "value": true} ] },
        { "name": "", "command": [] }
      ],
      "version": {"major": 1, "minor": 0} })");
    REQUIRE(list.ok);
    REQUIRE(list.tests.size() == 2);
    CHECK(list.tests[0].command == Args{"/p/b/t", "pass"});
    CHECK(list.tests[0].workingDir == fs::path("/p/b"));
    CHECK(list.tests[0].labels == Args{"slow", "x"});
    CHECK(list.tests[0].file == fs::path("/p/tests/CMakeLists.txt"));
    CHECK(list.tests[0].line == 5);
    CHECK_FALSE(list.tests[0].disabled);
    CHECK(list.tests[1].disabled);
    CHECK_FALSE(cm::parseCTestJson("nope").ok);
    CHECK_FALSE(cm::parseCTestJson("{}").ok);
}

TEST_CASE("reading ctest -V")
{
    using K = cm::CTestEvent::Kind;
    using S = cm::TestStatus;
    cm::CTestOutputParser parser;
    CHECK_FALSE(parser.line("test 2"));
    auto e = parser.line("    Start 2: fail one");
    REQUIRE(e);
    CHECK(e->kind == K::Start);
    CHECK(e->name == "fail one");
    CHECK_FALSE(parser.line("2: Test command: /p/b/t \"fail\""));
    CHECK_FALSE(parser.line("2: Working Directory: /p/b"));
    e = parser.line("2: t.cpp:3: check failed");
    REQUIRE(e);
    CHECK(e->kind == K::Output);
    CHECK(e->name == "fail one");
    CHECK(e->text == "t.cpp:3: check failed");
    CHECK_FALSE(parser.line("7: a test it hasn't seen start"));

    e = parser.line("3/4 Test #2: fail one .........................***Failed    0.25 sec");
    REQUIRE(e);
    CHECK(e->kind == K::Result);
    CHECK(e->name == "fail one");
    CHECK(e->status == S::Failed);
    CHECK(e->seconds == doctest::Approx(0.25));
    e = parser.line("2/4 Test #1: pass .............................   Passed    0.00 sec");
    REQUIRE(e);
    CHECK(e->status == S::Passed);
    CHECK(e->name == "pass");
    e = parser.line("1/4 Test #4: off ..............................***Not Run (Disabled)   0.00 sec");
    REQUIRE(e);
    CHECK(e->status == S::Skipped);
    e = parser.line("4/4 Test #3: skip .............................***Skipped   0.00 sec");
    REQUIRE(e);
    CHECK(e->status == S::Skipped);
    e = parser.line("1/1 Test #1: Suite.Crashes ....................***Exception: SegFault  0.01 sec");
    REQUIRE(e);
    CHECK(e->status == S::Failed);
    CHECK(e->name == "Suite.Crashes");
    CHECK(e->detail == "Exception: SegFault");
    CHECK_FALSE(parser.line("67% tests passed, 1 tests failed out of 3"));
}

TEST_CASE("the ctest commands")
{
    CHECK(cm::ctestNameRegex({"a", "Suite.Test/0", "x (y)"}) == R"(^(a|Suite\.Test/0|x \(y\))$)");
    CHECK(cm::ctestRunCommand("ctest", {}, 1) == Args{"ctest", "-V", "--no-tests=error"});
    CHECK(cm::ctestRunCommand("ctest", {"a"}, 4, "Debug") ==
          Args{"ctest", "-V", "--no-tests=error", "-C", "Debug", "-j", "4", "-R", "^(a)$"});
    CHECK(cm::ctestListCommand("ctest") == Args{"ctest", "--show-only=json-v1"});
    CHECK(cm::ctestProgram("cmake") == "ctest");
    CHECK(cm::testGroup("Suite.Test") == "Suite");
    CHECK(cm::testGroup("plain") == "");
    CHECK(cm::testGroup("has a. dot") == "");
}

TEST_CASE("ctest -V results with odd names")
{
    cm::CTestOutputParser parser;
    auto e = parser.line("1/2 Test #1: a very long test name that has no dots after it Passed    1.50 sec");
    REQUIRE(e);
    CHECK(e->name == "a very long test name that has no dots after it");
    e = parser.line("2/2 Test #2: fail One ....***Failed  Required regular expression not found. Regex=[ok]  0.01 sec");
    REQUIRE(e);
    CHECK(e->name == "fail One");
    CHECK(e->status == cm::TestStatus::Failed);
}
