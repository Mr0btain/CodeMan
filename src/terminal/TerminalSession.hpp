#pragma once

// One terminal tab: a program (the user's shell) on a Pty, a thread reading what it writes, and the screen that
// shows it. The UI thread calls poll() each frame to bring what was read into the screen; keys go straight to the
// program. When the program exits the screen stays, saying so, until the tab closes.

#include "terminal/Pty.hpp"
#include "terminal/TerminalScreen.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace cm {

class TerminalSession {
public:
    /** Starts [options]' program (the user's shell if it has none); false from running() with error() if not */
    explicit TerminalSession(PtyOptions options, std::size_t scrollback = 10000, std::function<void()> onData = {});
    ~TerminalSession();
    TerminalSession(const TerminalSession&) = delete;
    TerminalSession& operator=(const TerminalSession&) = delete;

    TerminalScreen& screen() { return screen_; }
    const TerminalScreen& screen() const { return screen_; }

    /** Brings what the program wrote into the screen: whether anything came. The UI thread's, each frame */
    bool poll();
    /** The cells the window has room for */
    void resize(int rows, int cols);

    bool running() const { return pty_ && !exited_; }
    /** It started, and has since exited */
    bool exited() const { return exited_; }
    int exitCode() const { return exitCode_; }
    const std::string& error() const { return error_; }
    /** The folder its shell is in now (after "cd"), where the system says */
    std::filesystem::path currentDirectory() const;
    /** Sends text as typed (for "Run in terminal") */
    void send(std::string_view bytes);

private:
    void readLoop();

    TerminalScreen screen_;
    std::unique_ptr<Pty> pty_;
    std::string error_;
    std::string startDir_;
    std::function<void()> onData_; // from the reader thread: something came, or the end
    std::thread reader_;
    std::mutex mutex_;
    std::string pending_;   // read, not yet in the screen
    std::atomic<bool> ended_{false}; // the reader saw the end
    bool exited_ = false;
    int exitCode_ = 0;
};

} // namespace cm
