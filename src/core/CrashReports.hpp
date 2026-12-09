#pragma once

// Crash reports (Phase 9, part 3). When CodeMan crashes (a signal such as SIGSEGV, an exception nobody caught, or on
// Windows an unhandled exception), a report is written to <data folder>/crashes/crash-<time>-<pid>.txt: the version,
// the system, what happened and the stack. Then the crash goes on as it would have, so the system still sees it. At
// the next start the user is shown it and chooses whether to report it, as a GitHub issue they read and send
// themselves. Nothing is sent on its own.

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

/**
 * Installs the crash handlers for this process. Reports go in [folder] (made now); [about] heads each one (the
 * version and the system). Call once, early, from the main thread
 */
void installCrashHandler(const std::filesystem::path& folder, const std::string& about);

/** "Linux 6.8.0 aarch64", "macOS 15.1 arm64", "Windows 10.0.26100 x64" */
std::string systemDescription();

struct CrashReport {
    std::filesystem::path file;
    std::string text;
};

/** Reports in [folder] the user hasn't been shown yet, newest first */
std::vector<CrashReport> unseenCrashReports(const std::filesystem::path& folder);

/** Marks a report as shown (crash-….txt becomes crash-….seen.txt), and keeps only the newest 10 reports */
void markCrashReportSeen(const std::filesystem::path& file);

/**
 * The URL of a new GitHub issue at [issuesUrl] (…/issues/new) filled in with [report]. The user's [home] folder is
 * written as ~, and the report is cut to keep the URL under what browsers and GitHub take, saying so
 */
std::string crashIssueUrl(const std::string& issuesUrl, const std::string& report, const std::string& home);

} // namespace cm
