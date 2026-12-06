#pragma once

// A program on a pseudo-terminal, for the Terminal window: the user's shell sees a real terminal (colors, line
// editing, full-screen programs), and CodeMan reads what it draws and writes what's typed.
// forkpty on Linux and macOS; ConPTY (CreatePseudoConsole, Windows 10 1809 and later) on Windows.

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cm {

struct PtyOptions {
    /** The program (looked up on PATH) and its arguments */
    std::vector<std::string> argv;
    std::string workingDir;
    /** Variables set on top of ours. TERM (xterm-256color) and COLORTERM (truecolor) are set already */
    std::vector<std::pair<std::string, std::string>> environment;
    int rows = 24;
    int cols = 80;
};

class Pty {
public:
    /** Starts it; null, with [error] saying why, if it couldn't */
    static std::unique_ptr<Pty> start(const PtyOptions& options, std::string& error);
    /** Ends the program (a hang-up, then a kill) if it still runs */
    ~Pty();

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;

    /** Blocks until the program writes; 0 once it has exited and everything it wrote is read. For a reader thread */
    std::size_t read(char* buffer, std::size_t size);
    /** What's typed, for the program; false once it can't take it */
    bool write(std::string_view data);
    /** The window's size in cells changed: the program hears of it (SIGWINCH) */
    void resize(int rows, int cols);
    /** Waits for the program to exit: its exit code, or -1 if a signal ended it */
    int wait();
    /** Ends it at once, without waiting: for another thread in read() */
    void terminate();
    int pid() const;
    /**
     * The folder the program is in now, where the system can say (Linux, macOS): what "cd" changed it to. Otherwise,
     * or when it can't be read, the one it started in
     */
    std::filesystem::path currentDirectory() const;

    /** The user's shell: $SHELL, or /bin/sh; on Windows pwsh, then powershell, then %COMSPEC% */
    static std::vector<std::string> defaultShell();

    struct Impl;

private:
    explicit Pty(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace cm
