#pragma once

// The processes running on this machine that a debugger can attach to: the user's own, not CodeMan itself.
// /proc on Linux, libproc on macOS, a Toolhelp snapshot on Windows.

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

struct ProcessInfo {
    int pid = 0;
    /** Its program's name (demo) */
    std::string name;
    /** Its command line, or its program's name where that can't be read */
    std::string command;
    /** Its executable, when known: the debugger reads its symbols from it */
    std::filesystem::path executable;
};

/** The current user's processes, newest (highest pid) first, without CodeMan */
std::vector<ProcessInfo> runningProcesses();

/**
 * Why attaching to another process may be refused on this machine, for a failed attach's message: on Linux, Yama's
 * ptrace_scope when it's 1 or more. Empty when nothing is known to stand in the way
 */
std::string attachRestriction();

} // namespace cm
