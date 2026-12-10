// Crash reports at the next start (Phase 9, part 3). The handler (core/CrashReports) wrote a report when CodeMan
// crashed; here the user is told, and chooses: report it as a GitHub issue, filled in for them to read, change and
// send in their browser; open the report; or not send it. Nothing is sent by CodeMan itself.

#include "Workbench.hpp"

#include "core/CrashReports.hpp"

#include <codeman/Version.hpp>
#include <tmui/App.hpp>
#include <tmui/Platform.hpp>
#include <tmui/components/Dialog.hpp>

#include <cstdlib>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** The user's home folder, which is written as ~ in what's sent */
std::string homeFolder()
{
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    return home ? fs::path(home).generic_string() : std::string();
}

} // namespace

void Workbench::showCrashReports()
{
    const std::vector<CrashReport> reports = unseenCrashReports(dataDir_ / "crashes");
    if (reports.empty())
        return;
    // The newest is the one offered; any others were from crashes before it, and are kept in the same folder
    const CrashReport report = reports.front();
    std::vector<fs::path> files;
    for (const CrashReport& r : reports)
        files.push_back(r.file);
    auto seen = [files] {
        for (const fs::path& file : files)
            markCrashReportSeen(file);
    };
    const bool canReport = *kIssuesUrl != '\0';
    // Two lines at most: the kit's dialog clips a longer text (DEVELOPING.md, traps)
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "CodeMan quit unexpectedly",
                         .description = canReport ? "A report was written. Reporting it opens a GitHub issue with it, "
                                                    "which you can read and change before you send it."
                                                  : "A report was written, in the crashes folder of CodeMan's data.",
                         .onDismiss = seen});
    dialog.addAction("Don't Send", {.variant = tmui::Variant::Secondary}, [dialog, seen]() mutable {
        seen();
        dialog.close();
    });
    fs::path shown = report.file;
    shown.replace_extension(".seen.txt");
    dialog.addAction("Open Report", {.variant = tmui::Variant::Secondary}, [this, dialog, seen, shown]() mutable {
        seen();
        dialog.close();
        openFile(shown);
    });
    if (canReport)
        dialog.addAction("Report on GitHub", {.variant = tmui::Variant::Primary}, [this, dialog, seen, text = report.text]() mutable {
            seen();
            dialog.close();
            app_.platform().openUrl(crashIssueUrl(kIssuesUrl, text, homeFolder()));
        });
}

} // namespace cm
