#pragma once

// Test results from JUnit's XML reports, which Gradle (build/test-results/<task>/TEST-*.xml) and Maven's Surefire
// and Failsafe (target/surefire-reports, target/failsafe-reports) write: one <testsuite> per class, one <testcase>
// per test, with <failure>, <error> or <skipped> inside one that didn't pass.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct JUnitCase {
    enum class Status { Passed, Failed, Skipped };
    /** "demo.GreeterTest" */
    std::string className;
    /** "greetsEveryone()" as JUnit 5 names it, or "greetsEveryone" */
    std::string name;
    Status status = Status::Passed;
    /** The failure's message: "expected: <1> but was: <2>" */
    std::string message;
    /** The failure's stack trace, and what the test printed */
    std::string output;
    double seconds = 0;
};

/** The test cases in one report */
std::vector<JUnitCase> parseJUnitXml(std::string_view xml);

/**
 * The reports under [root] (its modules too, a few folders deep), written at or after [since] (0: any): the
 * TEST-*.xml files in build/test-results and target/surefire-reports or failsafe-reports
 */
std::vector<std::filesystem::path> findJUnitReports(const std::filesystem::path& root,
                                                    std::filesystem::file_time_type since = {});

/** A test's name for a filter: Gradle's --tests "demo.GreeterTest.greets", Maven's -Dtest="demo.GreeterTest#greets" */
std::string javaTestFilter(const JUnitCase& test, bool maven);

} // namespace cm
