#pragma once

// CTest, as data: the tests a build folder has (`ctest --show-only=json-v1`), the command that runs some of them, and
// reading what `ctest -V` prints as it runs: which test starts, each test's output, and each result. GoogleTest,
// Catch2 and doctest tests come through CTest by name (gtest_discover_tests, catch_discover_tests,
// doctest_discover_tests). Running ctest and showing results is the app's (Tests).

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct CTestCase {
    std::string name;
    std::vector<std::string> command;
    std::filesystem::path workingDir;
    std::vector<std::string> labels;
    /** Where add_test (or the discover call) is, if CTest says */
    std::filesystem::path file;
    int line = 0;
    bool disabled = false;
};

struct CTestList {
    bool ok = false;
    std::string error;
    std::vector<CTestCase> tests;
};

/** Reads `ctest --show-only=json-v1` */
CTestList parseCTestJson(std::string_view json);

enum class TestStatus { NotRun, Queued, Running, Passed, Failed, Skipped };

/** What a line of `ctest -V` says */
struct CTestEvent {
    enum class Kind { Start, Output, Result };
    Kind kind = Kind::Output;
    std::string name;
    /** Output: the test's line */
    std::string text;
    /** Result */
    TestStatus status = TestStatus::NotRun;
    /** Result: "Failed", "Exception: SegFault", "Timeout", "Not Run (Disabled)" */
    std::string detail;
    double seconds = 0;
};

class CTestOutputParser {
public:
    /** Reads one line (without its newline); what it says about a test, if anything */
    std::optional<CTestEvent> line(std::string_view line);

private:
    // "Start 3: name" tells which test a "3: ..." line belongs to
    std::map<int, std::string> names_;
};

/** The ctest beside [cmake] (cmake.path), or "ctest" */
std::string ctestProgram(const std::string& cmake);

/** An exact-match regex for -R: ^(a|b\.c)$ */
std::string ctestNameRegex(const std::vector<std::string>& names);

/**
 * The command that runs [names] (empty: all of them), verbosely, [jobs] at a time, in the build folder;
 * [configuration] is passed for a multi-config generator
 */
std::vector<std::string> ctestRunCommand(const std::string& ctest, const std::vector<std::string>& names, int jobs,
                                         const std::string& configuration = {});

/** The command that lists the tests, as JSON */
std::vector<std::string> ctestListCommand(const std::string& ctest, const std::string& configuration = {});

/** "Suite" of "Suite.Test" (GoogleTest's names) or "Suite/Test", empty for a name without one */
std::string testGroup(const std::string& name);

} // namespace cm
