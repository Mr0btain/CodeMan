#pragma once

// A child process with its stdin and stdout as pipes, for language servers, debug adapters, CMake and builds. stderr
// goes to ours, or into stdout for tools whose errors you read with their output.
// POSIX (posix_spawn) on Linux and macOS, CreateProcess on Windows.

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

class Process {
public:
    /**
     * Starts [argv][0] (looked up on PATH) in [workingDir]; null and logs why if it can't. [mergeErrors] sends its
     * stderr into the same pipe as its stdout
     */
    static std::unique_ptr<Process> start(const std::vector<std::string>& argv, const std::string& workingDir = {},
                                          bool mergeErrors = false);
    ~Process();

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    /** Writes everything; false once the pipe is closed */
    bool write(std::string_view data);
    /** Blocks until some output arrives; 0 at end of output */
    std::size_t read(char* buffer, std::size_t size);
    /** Closes stdin, so a well-behaved child exits */
    void closeInput();
    /** Waits up to [timeoutMs] for it to exit, then kills it */
    void stop(int timeoutMs = 2000);
    /** Waits for it to exit; its exit code, or -1 if a signal ended it */
    int wait();
    /** Kills it without waiting: for another thread that's in wait() or read() */
    void terminate();

    struct Impl;

private:
    explicit Process(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

/** The full path of [program] on PATH (adding .exe on Windows), or empty */
std::string findOnPath(std::string_view program);

} // namespace cm
