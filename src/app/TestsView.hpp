#pragma once

// The Tests tool window: the project's tests as a tree on the left (grouped by GoogleTest suite, "Suite.Test"), each
// with its status and time; on the right, the chosen test's output, or all of ctest's when none is chosen. Places in
// the output (file:line) open on click. Double-clicking a test or a group runs it.

#include "project/BuildOutput.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class OutputView;
class Tests;

class TestsView {
public:
    explicit TestsView(Rml::Element* content);
    ~TestsView();

    /** Shows [tests] as they are now */
    void show(const Tests& tests);
    /** The chosen test, or the group as "Suite.*"; empty for none */
    const std::string& selected() const { return selected_; }
    /** The tests the selection covers: the test, a group's tests, or none */
    std::vector<std::string> selectedNames(const Tests& tests) const;
    void select(const std::string& name);
    std::size_t rowCount() const { return rows_; }
    void focus();

    /** Run these (a double-click) */
    std::function<void(const std::vector<std::string>& names)> onRun;
    /** The selection changed: call show() */
    std::function<void()> onSelect;
    std::function<void(const BuildProblem& problem)> onOpen;

private:
    void showOutput(const Tests& tests);

    Rml::Element* summary_ = nullptr;
    Rml::Element* list_ = nullptr;
    std::unique_ptr<OutputView> output_;
    std::string selected_;
    std::size_t rows_ = 0;
    // What the output pane shows, to redraw only when it changes
    std::string shownKey_;
    std::vector<BuildProblem> problems_;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
