#pragma once

// The Debug tool window. Its header switches between three views:
//
// - Debugger: on the left, what the session is doing ("Paused at a breakpoint"), a choice of thread when there's more
//   than one, and the chosen thread's frames, the chosen one marked; on the right, the variables tree: scopes, then variables, each with its value and type.
//   Clicking a frame chooses it; clicking a row with children opens or closes it. Above the tree, a field adds a
//   watch (Enter); watches come first in the tree, each with a cross to remove it. Double-clicking a variable sets its
//   value; double-clicking a watch changes its expression.
// - Console: the adapter's output (the program's, and the debugger's messages), with a field that runs what's typed
//   in the chosen frame as a debugger command (gdb's or lldb's: "print x", "info frame").
// - Breakpoints: all of them, on lines (by file), on functions, and on C++ exceptions. Each has a box to turn it on
//   or off, what it says (a condition, a hit count, a log message), and why the debugger couldn't place it. Clicking a
//   line breakpoint shows its line; double-clicking one, or its pencil, edits it; its cross removes it.
//
// Breakpoint rows are named by a key: "L" + line (from 0) + ":" + file, "F" + function, or "Xthrown" and "Xcaught".

#include <tmui/components/Selection.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class Debugs;
class OutputView;

class DebugView {
public:
    enum class Pane { Debugger, Console, Breakpoints };
    /** The header's names for the panes, in order */
    static std::vector<std::string> paneNames();

    explicit DebugView(Rml::Element* content);
    ~DebugView();

    /** Shows the session (and the breakpoints) as they are now */
    void show(const Debugs& debugs);
    OutputView& console() { return *console_; }
    void showPane(Pane pane);
    void showPane(const std::string& name);
    Pane pane() const { return pane_; }
    std::string paneName() const;
    std::size_t frameRows() const { return frameRows_; }
    /** Whether the thread choice shows, and how many threads it offers */
    bool threadChoiceShown() const;
    std::size_t threadChoices() const { return threadChoices_; }
    std::size_t variableRows() const { return variableRows_; }
    std::size_t breakpointRows() const { return breakpointRows_; }
    void focus();

    /** The key of a line breakpoint's row */
    static std::string lineKey(const std::filesystem::path& file, int line);

    std::function<void(int index)> onFrame;
    /** Another thread was chosen, by its id */
    std::function<void(int id)> onThread;
    std::function<void(const std::string& path)> onToggle;
    std::function<void(const std::string& expression)> onAddWatch;
    std::function<void(int index)> onRemoveWatch;
    std::function<void(int index)> onEditWatch;
    /** A variable's row was double-clicked: set its value */
    std::function<void(const std::string& path)> onSetValue;
    /** A breakpoint's row was clicked (show its line), or double-clicked (edit it) */
    std::function<void(const std::string& key)> onBreakpointOpen;
    std::function<void(const std::string& key)> onBreakpointEdit;
    std::function<void(const std::string& key, bool enabled)> onBreakpointEnable;
    std::function<void(const std::string& key)> onBreakpointRemove;
    std::function<void()> onAddFunctionBreakpoint;
    std::function<void()> onRemoveAllBreakpoints;

private:
    Rml::Element* main_ = nullptr;
    Rml::Element* status_ = nullptr;
    Rml::Element* frames_ = nullptr;
    Rml::Element* threadsRow_ = nullptr;
    tmui::Dropdown threads_;
    std::string shownThreads_;
    std::size_t threadChoices_ = 0;
    Rml::Element* variables_ = nullptr;
    Rml::Element* watchInput_ = nullptr;
    Rml::Element* consolePane_ = nullptr;
    Rml::Element* breakpointsPane_ = nullptr;
    Rml::Element* breakpointList_ = nullptr;
    std::unique_ptr<OutputView> console_;
    Pane pane_ = Pane::Debugger;
    std::size_t frameRows_ = 0;
    std::size_t variableRows_ = 0;
    std::size_t breakpointRows_ = 0;
    // What's shown, to rebuild only what changed
    std::string shownFrames_;
    std::string shownVariables_;
    std::string shownBreakpoints_;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
