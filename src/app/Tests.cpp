#include "Tests.hpp"

#include "Builds.hpp"
#include "CMakeProjects.hpp"
#include "ProcessRunner.hpp"

#include <algorithm>
#include <thread>

namespace cm {

namespace fs = std::filesystem;

Tests::Tests(tmui::App& app, CMakeProjects& cmake, Builds& builds)
    : app_(app), cmake_(cmake), builds_(builds), runner_(std::make_unique<ProcessRunner>(app)),
      lister_(std::make_unique<ProcessRunner>(app))
{
    runner_->onOutput = [this](const std::string& chunk) {
        partial_ += chunk;
        std::size_t newline;
        while ((newline = partial_.find('\n')) != std::string::npos) {
            std::string text = partial_.substr(0, newline);
            partial_.erase(0, newline + 1);
            if (!text.empty() && text.back() == '\r')
                text.pop_back();
            line(text);
        }
    };
    runner_->onExit = [this](int code) { finish(code); };
    lister_->onOutput = [this](const std::string& chunk) { listing_ += chunk; };
    lister_->onExit = [this](int) {
        discovering_ = false;
        ++discoveries_;
        CTestList list = parseCTestJson(listing_);
        listing_.clear();
        if (list.ok) {
            // Results stay with the tests that are still there
            std::vector<Item> items;
            for (CTestCase& c : list.tests) {
                Item item;
                if (const Item* old = find(c.name))
                    item = *old;
                item.info = std::move(c);
                items.push_back(std::move(item));
            }
            items_ = std::move(items);
        }
        changed();
        if (discoverAgain_) {
            discoverAgain_ = false;
            discover();
        }
    };
}

Tests::~Tests() = default;

void Tests::changed()
{
    if (onChange)
        onChange();
}

const Tests::Item* Tests::find(const std::string& name) const
{
    for (const Item& item : items_)
        if (item.info.name == name)
            return &item;
    return nullptr;
}

Tests::Item* Tests::findItem(const std::string& name) { return const_cast<Item*>(find(name)); }

int Tests::count(TestStatus status) const
{
    return int(std::count_if(items_.begin(), items_.end(), [&](const Item& i) { return i.status == status; }));
}

std::string Tests::configuration() const
{
    const CMakeModel& model = cmake_.model();
    return isMultiConfigGenerator(model.generator) ? model.configuration : std::string();
}

void Tests::discover()
{
    const CMakeProfile* profile = cmake_.profile();
    if (!profile || cmake_.kind() != CMakeProjects::Kind::CMake || !cmake_.trusted() ||
        cmake_.state() == CMakeProjects::State::Untrusted)
        return;
    std::error_code ec;
    if (!fs::exists(profile->buildDir / "CTestTestfile.cmake", ec)) {
        // No enable_testing()
        if (!items_.empty()) {
            items_.clear();
            changed();
        }
        return;
    }
    if (discovering_) {
        discoverAgain_ = true;
        return;
    }
    listing_.clear();
    discovering_ = lister_->start(ctestListCommand(ctestProgram(cmake_.program()), configuration()), profile->buildDir,
                                  cmake_.environment());
    if (!discovering_ && onMessage)
        onMessage("ctest didn't start, so the project's tests can't be listed");
}

void Tests::setResults(std::vector<Item> items)
{
    items_ = std::move(items);
    state_ = State::Idle;
    ++runs_;
    changed();
    if (onFinished)
        onFinished(count(TestStatus::Passed), count(TestStatus::Failed));
}

std::vector<std::string> Tests::failed() const
{
    std::vector<std::string> names;
    for (const Item& item : items_)
        if (item.status == TestStatus::Failed)
            names.push_back(item.info.name);
    return names;
}

bool Tests::rerunFailed()
{
    std::vector<std::string> failed;
    for (const Item& item : items_)
        if (item.status == TestStatus::Failed)
            failed.push_back(item.info.name);
    if (failed.empty()) {
        if (onMessage)
            onMessage("No tests failed last time");
        return false;
    }
    return run(failed);
}

bool Tests::run(const std::vector<std::string>& names)
{
    if (cmake_.kind() != CMakeProjects::Kind::CMake || cmake_.state() == CMakeProjects::State::Untrusted ||
        cmake_.state() == CMakeProjects::State::None) {
        if (onMessage)
            onMessage(cmake_.kind() != CMakeProjects::Kind::CMake
                          ? "Only CMake projects' tests can be run, through CTest"
                          : "Running tests runs this project's code. " + cmake_.trustHint());
        return false;
    }
    runner_->stop();
    running_ = names;
    output_.clear();
    partial_.clear();
    parser_ = {};
    // What's about to run is queued, and its last output goes
    for (Item& item : items_)
        if (names.empty() || std::find(names.begin(), names.end(), item.info.name) != names.end()) {
            item.status = TestStatus::Queued;
            item.output.clear();
            item.detail.clear();
            item.seconds = 0;
        }
    if (!builds_.build("", BuildAction::Build)) {
        for (Item& item : items_)
            if (item.status == TestStatus::Queued)
                item.status = TestStatus::NotRun;
        changed();
        return false;
    }
    state_ = State::Building;
    changed();
    return true;
}

void Tests::buildFinished(bool ok)
{
    if (state_ != State::Building)
        return;
    if (!ok) {
        output_ = "The build failed, so the tests didn't run. Its errors are in the Build window.\n";
        for (Item& item : items_)
            if (item.status == TestStatus::Queued)
                item.status = TestStatus::NotRun;
        state_ = State::Idle;
        ++runs_;
        changed();
        if (onMessage)
            onMessage("The build failed, so the tests didn't run");
        return;
    }
    launch();
}

void Tests::launch()
{
    const CMakeProfile* profile = cmake_.profile();
    if (!profile) {
        state_ = State::Idle;
        changed();
        return;
    }
    const int jobs = int(std::max(1u, std::thread::hardware_concurrency()));
    const std::vector<std::string> command =
        ctestRunCommand(ctestProgram(cmake_.program()), running_, jobs, configuration());
    output_ = showCommand(command) + "\n";
    if (!runner_->start(command, profile->buildDir, cmake_.environment())) {
        output_ += "ctest didn't start.\n";
        state_ = State::Idle;
        ++runs_;
        changed();
        return;
    }
    state_ = State::Running;
    changed();
}

void Tests::line(const std::string& text)
{
    output_ += text;
    output_ += '\n';
    const std::optional<CTestEvent> event = parser_.line(text);
    if (!event)
        return;
    Item* item = findItem(event->name);
    if (!item) {
        // A test the list didn't have yet (discovered by the build): add it
        Item added;
        added.info.name = event->name;
        items_.push_back(std::move(added));
        item = &items_.back();
    }
    switch (event->kind) {
    case CTestEvent::Kind::Start:
        item->status = TestStatus::Running;
        item->output.clear();
        break;
    case CTestEvent::Kind::Output:
        item->output.push_back(event->text);
        return; // the status didn't change: no need to redraw the list
    case CTestEvent::Kind::Result:
        item->status = event->status;
        item->detail = event->detail;
        item->seconds = event->seconds;
        break;
    }
    changed();
}

void Tests::finish(int exitCode)
{
    if (!partial_.empty()) {
        std::string rest;
        rest.swap(partial_);
        line(rest);
    }
    // What didn't get a result didn't run
    for (Item& item : items_)
        if (item.status == TestStatus::Queued || item.status == TestStatus::Running)
            item.status = TestStatus::NotRun;
    state_ = State::Idle;
    ++runs_;
    output_ += "\nctest exited with code " + std::to_string(exitCode) + ".\n";
    changed();
    if (onFinished)
        onFinished(count(TestStatus::Passed), count(TestStatus::Failed));
}

void Tests::stop()
{
    if (state_ == State::Building)
        builds_.stop();
    else if (state_ == State::Running)
        runner_->stop();
    else
        return;
    for (Item& item : items_)
        if (item.status == TestStatus::Queued || item.status == TestStatus::Running)
            item.status = TestStatus::NotRun;
    output_ += "\nStopped.\n";
    state_ = State::Idle;
    ++runs_;
    changed();
}

void Tests::reset()
{
    runner_->stop();
    lister_->stop();
    discovering_ = discoverAgain_ = false;
    state_ = State::Idle;
    items_.clear();
    output_.clear();
    partial_.clear();
    listing_.clear();
    changed();
}

} // namespace cm
