#include "TestsView.hpp"

#include "OutputView.hpp"
#include "Tests.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <cstdio>
#include <map>

namespace cm {

namespace fs = std::filesystem;

namespace {

const char* statusIcon(TestStatus status)
{
    switch (status) {
    case TestStatus::Passed:
        return "tm://icons/check-circle.svg";
    case TestStatus::Failed:
        return "tm://icons/alert-circle.svg";
    case TestStatus::Skipped:
        return "tm://icons/minus.svg";
    case TestStatus::Queued:
        return "tm://icons/clock.svg";
    case TestStatus::Running:
        return "tm://icons/spinner.svg";
    case TestStatus::NotRun:
        break;
    }
    return "codeman://icons/circle.svg";
}

const char* statusClass(TestStatus status)
{
    switch (status) {
    case TestStatus::Passed:
        return "cm-test-passed";
    case TestStatus::Failed:
        return "cm-test-failed";
    case TestStatus::Skipped:
        return "cm-test-skipped";
    case TestStatus::Queued:
        return "cm-test-queued";
    case TestStatus::Running:
        return "cm-test-running tm-spinner";
    case TestStatus::NotRun:
        break;
    }
    return "cm-test-notrun";
}

const char* statusWord(TestStatus status)
{
    switch (status) {
    case TestStatus::Passed:
        return "Passed";
    case TestStatus::Failed:
        return "Failed";
    case TestStatus::Skipped:
        return "Skipped";
    case TestStatus::Queued:
        return "Queued";
    case TestStatus::Running:
        return "Running";
    case TestStatus::NotRun:
        break;
    }
    return "Not run";
}

/** A group's status: failed if one failed, running if one runs, passed if all that ran passed */
TestStatus groupStatus(const std::vector<const Tests::Item*>& items)
{
    bool any = false, allPassed = true;
    for (const Tests::Item* i : items) {
        if (i->status == TestStatus::Failed)
            return TestStatus::Failed;
        if (i->status == TestStatus::Running || i->status == TestStatus::Queued)
            return i->status;
        any = any || i->status != TestStatus::NotRun;
        allPassed = allPassed && (i->status == TestStatus::Passed || i->status == TestStatus::Skipped);
    }
    return !any ? TestStatus::NotRun : allPassed ? TestStatus::Passed : TestStatus::NotRun;
}

std::string seconds(double s)
{
    char text[32];
    if (s < 1.0)
        std::snprintf(text, sizeof text, "%d ms", int(s * 1000 + 0.5));
    else
        std::snprintf(text, sizeof text, "%.2f s", s);
    return text;
}

} // namespace

TestsView::TestsView(Rml::Element* content)
{
    content->SetInnerRML("<div class=\"cm-tests-tree\"><div class=\"cm-tests-summary tm-caption tm-muted\"/>"
                         "<div class=\"cm-tests-list tm-scroll\" tabindex=\"0\"/></div>"
                         "<div class=\"cm-tests-output\"/>");
    Rml::Element* tree = content->GetChild(0);
    summary_ = tree->GetChild(0);
    list_ = tree->GetChild(1);
    output_ = std::make_unique<OutputView>(content->GetChild(1));
    const std::weak_ptr<char> alive = alive_;
    output_->onOpen = [this, alive](int index) {
        if (!alive.expired() && index >= 0 && std::size_t(index) < problems_.size() && onOpen)
            onOpen(problems_[index]);
    };
    auto rowName = [this](Rml::Event& event) -> std::string {
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* name = e->GetAttribute("data-name"))
                return name->Get<Rml::String>();
        return {};
    };
    listen(list_, Rml::EventId::Click, [this, alive, rowName](Rml::Event& event) {
        if (alive.expired())
            return;
        select(rowName(event));
    });
    listenDoubleClick(list_, [this, alive, rowName](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string name = rowName(event);
        if (name.empty() || !onRun)
            return;
        // A group runs its tests: the workbench asks for them
        event.StopPropagation();
        select(name);
        onRun({name});
    });
}

TestsView::~TestsView() = default;

void TestsView::focus() { list_->Focus(); }

void TestsView::select(const std::string& name)
{
    if (name == selected_)
        return;
    selected_ = name;
    if (onSelect)
        onSelect();
}

std::vector<std::string> TestsView::selectedNames(const Tests& tests) const
{
    std::vector<std::string> names;
    if (selected_.size() > 2 && selected_.compare(selected_.size() - 2, 2, ".*") == 0) {
        const std::string group = selected_.substr(0, selected_.size() - 2);
        for (const Tests::Item& i : tests.items())
            if (testGroup(i.info.name) == group)
                names.push_back(i.info.name);
    } else if (tests.find(selected_)) {
        names.push_back(selected_);
    }
    return names;
}

void TestsView::show(const Tests& tests)
{
    // Groups in the order their first test comes, then the tests without one
    std::vector<std::string> order;
    std::map<std::string, std::vector<const Tests::Item*>> groups;
    for (const Tests::Item& item : tests.items()) {
        const std::string group = testGroup(item.info.name);
        if (!groups.count(group))
            order.push_back(group);
        groups[group].push_back(&item);
    }
    std::string rml;
    rows_ = 0;
    auto row = [&](const std::string& name, const std::string& label, TestStatus status, const std::string& trailing,
                   bool indent, bool group) {
        rml += "<div class=\"cm-test-row" + std::string(indent ? " cm-test-indent" : "") +
               (group ? " cm-test-group" : "") + (name == selected_ ? " cm-selected" : "") + "\" data-name=\"" +
               escapeRml(name) + "\"><svg class=\"cm-test-icon " + statusClass(status) + "\" src=\"" +
               statusIcon(status) + "\"/><span class=\"tm-body cm-test-name\">" + escapeRml(label) +
               "</span><span class=\"tm-caption tm-faint cm-test-trailing\">" + escapeRml(trailing) + "</span></div>";
        ++rows_;
    };
    for (const std::string& group : order) {
        const auto& items = groups[group];
        const bool grouped = !group.empty();
        if (grouped) {
            double total = 0;
            for (const Tests::Item* i : items)
                total += i->seconds;
            row(group + ".*", group, groupStatus(items), total > 0 ? seconds(total) : "", false, true);
        }
        for (const Tests::Item* i : items) {
            const std::string label = grouped ? i->info.name.substr(group.size() + 1) : i->info.name;
            std::string trailing;
            if (i->status == TestStatus::Failed && i->detail != "Failed")
                trailing = i->detail + "  ";
            if (i->status == TestStatus::Passed || i->status == TestStatus::Failed)
                trailing += seconds(i->seconds);
            else if (i->info.disabled)
                trailing = "Disabled";
            row(i->info.name, label, i->status, trailing, grouped, false);
        }
    }
    if (tests.items().empty())
        rml = "<div class=\"tm-body tm-muted cm-tests-empty\">" +
              std::string(tests.discovering() ? "Looking for tests…"
                                              : "No tests. Add them with enable_testing() and add_test() (or "
                                                "gtest_discover_tests) in CMakeLists.txt.") +
              "</div>";
    list_->SetInnerRML(rml);

    const int passed = tests.count(TestStatus::Passed), failed = tests.count(TestStatus::Failed),
              skipped = tests.count(TestStatus::Skipped);
    std::string summary = std::to_string(tests.items().size()) + (tests.items().size() == 1 ? " test" : " tests");
    if (passed || failed || skipped)
        summary += ": " + std::to_string(passed) + " passed, " + std::to_string(failed) + " failed" +
                   (skipped ? ", " + std::to_string(skipped) + " skipped" : "");
    if (tests.state() == Tests::State::Building)
        summary += " · building…";
    else if (tests.state() == Tests::State::Running)
        summary += " · running…";
    summary_->SetInnerRML(escapeRml(summary));
    showOutput(tests);
}

void TestsView::showOutput(const Tests& tests)
{
    const Tests::Item* item = tests.find(selected_);
    // What's shown, and how much of it
    const std::string key = item ? "t:" + selected_ + ":" + std::to_string(item->output.size()) + ":" +
                                       std::to_string(int(item->status))
                                 : "all:" + std::to_string(tests.output().size());
    if (key == shownKey_)
        return;
    shownKey_ = key;
    output_->clear();
    problems_.clear();
    auto add = [&](const std::string& text, const fs::path& dir, const std::string& tone) {
        int index = -1;
        if (!dir.empty())
            if (std::optional<BuildProblem> p = parseFileReference(text, dir)) {
                std::error_code ec;
                if (fs::is_regular_file(p->file, ec)) {
                    index = int(problems_.size());
                    problems_.push_back(std::move(*p));
                }
            }
        std::string lineTone = tone;
        if (index >= 0)
            lineTone = problems_[index].severity == BuildProblem::Severity::Error ? "error" : "note";
        output_->addLine(text, index, lineTone, index >= 0);
    };
    if (item) {
        std::string head = item->info.name + ": " + statusWord(item->status);
        if (item->status == TestStatus::Failed && item->detail != "Failed")
            head += " (" + item->detail + ")";
        if (item->status == TestStatus::Passed || item->status == TestStatus::Failed)
            head += " in " + seconds(item->seconds);
        add(head, {}, item->status == TestStatus::Failed ? "error" : item->status == TestStatus::Passed ? "success" : "note");
        if (!item->info.command.empty()) {
            std::string command = "$";
            for (const std::string& arg : item->info.command)
                command += " " + (arg.find(' ') == std::string::npos ? arg : "\"" + arg + "\"");
            add(command, {}, "note");
        }
        const fs::path dir = item->info.workingDir.empty() && !item->info.command.empty()
                                 ? fs::path(item->info.command.front()).parent_path()
                                 : item->info.workingDir;
        for (const std::string& text : item->output)
            add(text, dir, "");
        return;
    }
    std::size_t start = 0;
    const std::string& all = tests.output();
    while (start < all.size()) {
        std::size_t end = all.find('\n', start);
        if (end == std::string::npos)
            end = all.size();
        add(all.substr(start, end - start), {}, "");
        start = end + 1;
    }
}

} // namespace cm
