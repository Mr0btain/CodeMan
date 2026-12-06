#pragma once

// The Debug tool window. Its header switches between two views:
//
// - Debugger: on the left, what the session is doing ("Paused at a breakpoint") and the stopped thread's frames,
//   the chosen one marked; on the right, the variables tree: scopes, then variables, each with its value and type.
//   Clicking a frame chooses it; clicking a row with children opens or closes it.
// - Console: the adapter's output (the program's, and the debugger's messages), with a field that runs what's typed
//   in the chosen frame as a debugger command (gdb's or lldb's: "print x", "info frame").

#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class Debugs;
class OutputView;

class DebugView {
public:
    explicit DebugView(Rml::Element* content);
    ~DebugView();

    /** Shows the session as it is now */
    void show(const Debugs& debugs);
    OutputView& console() { return *console_; }
    /** Switches to the console (true) or the frames and variables */
    void showConsole(bool console);
    bool consoleShown() const { return console_shown_; }
    std::size_t frameRows() const { return frameRows_; }
    std::size_t variableRows() const { return variableRows_; }
    void focus();

    std::function<void(int index)> onFrame;
    std::function<void(const std::string& path)> onToggle;

private:
    Rml::Element* main_ = nullptr;
    Rml::Element* status_ = nullptr;
    Rml::Element* frames_ = nullptr;
    Rml::Element* variables_ = nullptr;
    Rml::Element* consolePane_ = nullptr;
    std::unique_ptr<OutputView> console_;
    bool console_shown_ = false;
    std::size_t frameRows_ = 0;
    std::size_t variableRows_ = 0;
    // What's shown, to rebuild only what changed
    std::string shownFrames_;
    std::string shownVariables_;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
