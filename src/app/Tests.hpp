#pragma once

// A CMake project's tests, through CTest:
//
// - Discovery: `ctest --show-only=json-v1` in the build folder, after each configure and each build (GoogleTest's
//   gtest_discover_tests lists its tests at build time). Results stay with tests whose names stay.
// - Running: all tests, some, or the ones that failed last. The project is built first (all targets: CodeMan can't
//   tell which build the tests), then `ctest -V` runs them, and each test's status and output arrive as it goes.
// - Only a trusted project's tests are listed or run: both run its code.

#include "project/CTest.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Builds;
class CMakeProjects;
class ProcessRunner;

class Tests {
public:
    enum class State { Idle, Building, Running };

    struct Item {
        CTestCase info;
        TestStatus status = TestStatus::NotRun;
        /** ctest's word for it: "Failed", "Exception: SegFault" */
        std::string detail;
        double seconds = 0;
        std::vector<std::string> output;
    };

    Tests(tmui::App& app, CMakeProjects& cmake, Builds& builds);
    ~Tests();

    /** Lists the tests again, in the background */
    void discover();
    /** Builds, then runs [names] (empty: all); false (and onMessage says why) if it can't */
    bool run(const std::vector<std::string>& names = {});
    /** Runs the tests that failed last time */
    bool rerunFailed();
    /** The names of the tests that failed last time */
    std::vector<std::string> failed() const;
    void stop();
    /** A build finished: runs the tests that waited for it */
    void buildFinished(bool ok);
    /** The project closed or changed */
    void reset();
    /**
     * Results that came another way (a Gradle or Maven test run's JUnit reports): they replace the list, as a run
     * that just ended
     */
    void setResults(std::vector<Item> items);

    const std::vector<Item>& items() const { return items_; }
    const Item* find(const std::string& name) const;
    State state() const { return state_; }
    bool busy() const { return state_ != State::Idle; }
    bool discovering() const { return discovering_; }
    int count(TestStatus status) const;
    /** All that ctest printed in the last run */
    const std::string& output() const { return output_; }
    /** How many runs and listings have finished, for tests */
    int runs() const { return runs_; }
    int discoveries() const { return discoveries_; }

    /** The list or a status changed */
    std::function<void()> onChange;
    std::function<void(const std::string&)> onMessage;
    /** A run ended by itself (not stopped) */
    std::function<void(int passed, int failed)> onFinished;

private:
    void launch();
    void line(const std::string& text);
    void finish(int exitCode);
    Item* findItem(const std::string& name);
    std::string configuration() const;
    void changed();

    tmui::App& app_;
    CMakeProjects& cmake_;
    Builds& builds_;
    std::unique_ptr<ProcessRunner> runner_;
    std::unique_ptr<ProcessRunner> lister_;
    std::vector<Item> items_;
    State state_ = State::Idle;
    std::vector<std::string> running_;
    CTestOutputParser parser_;
    std::string partial_;
    std::string output_;
    std::string listing_;
    bool discovering_ = false;
    bool discoverAgain_ = false;
    int runs_ = 0;
    int discoveries_ = 0;
};

} // namespace cm
