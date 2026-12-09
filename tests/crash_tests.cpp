#include "core/CrashReports.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

#include <fstream>
#include <stdexcept>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

void writeFile(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

#ifndef _WIN32
/** Runs [crash] in a child process with the handler installed; returns the signal it died of */
template <typename F>
int crashInChild(const fs::path& folder, F crash)
{
    const pid_t child = fork();
    if (child == 0) {
        cm::installCrashHandler(folder, "CodeMan 9.9.9\nSystem: test\n");
        crash();
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}
#endif

} // namespace

TEST_SUITE("crash reports") {

#ifndef _WIN32
TEST_CASE("a crash writes a report, then dies as it would have")
{
    TempDir dir;
    const fs::path folder = dir.path / "crashes";
    CHECK(crashInChild(folder, [] { raise(SIGSEGV); }) == SIGSEGV);
    auto reports = cm::unseenCrashReports(folder);
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].text.rfind("CodeMan 9.9.9\nSystem: test\nSignal: SIGSEGV", 0) == 0);
    CHECK(reports[0].text.find("Stack:\n") != std::string::npos);
    // The stack has frames in it, one per line
    CHECK(reports[0].text.size() > reports[0].text.find("Stack:\n") + 20);
    CHECK((fs::status(reports[0].file).permissions() & fs::perms::others_read) == fs::perms::none);

    // An exception nobody caught says what it was (on a thread of its own: in this one doctest would catch it)
    const int signal = crashInChild(folder, [] { std::thread([] { throw std::runtime_error("the buffer ran dry"); }).join(); });
    CHECK(signal == SIGABRT);
    reports = cm::unseenCrashReports(folder);
    REQUIRE(reports.size() == 2);
    bool found = false;
    for (const auto& report : reports)
        found = found || (report.text.find("Signal: SIGABRT") != std::string::npos &&
                          report.text.find("Uncaught exception: the buffer ran dry") != std::string::npos);
    CHECK(found);
}
#endif

TEST_CASE("reports are shown once, and the newest 10 kept")
{
    TempDir dir;
    const fs::path folder = dir.path / "crashes";
    writeFile(folder / "crash-1800000000-10.txt", "old");
    writeFile(folder / "crash-1800000100-20.txt", "new");
    writeFile(folder / "notes.txt", "not a report");
    auto reports = cm::unseenCrashReports(folder);
    REQUIRE(reports.size() == 2);
    CHECK(reports[0].text == "new");
    CHECK(reports[1].text == "old");
    cm::markCrashReportSeen(reports[0].file);
    CHECK(fs::exists(folder / "crash-1800000100-20.seen.txt"));
    REQUIRE(cm::unseenCrashReports(folder).size() == 1);
    CHECK(cm::unseenCrashReports(folder)[0].text == "old");

    for (int i = 0; i < 12; ++i)
        writeFile(folder / ("crash-17000000" + std::to_string(10 + i) + "-1.seen.txt"), "x");
    cm::markCrashReportSeen(folder / "crash-1800000000-10.txt");
    int left = 0;
    for (const auto& entry : fs::directory_iterator(folder))
        left += entry.path().filename().string().rfind("crash-", 0) == 0;
    CHECK(left == 10);
    CHECK(fs::exists(folder / "notes.txt"));
}

TEST_CASE("a report as a GitHub issue")
{
    const std::string report = "CodeMan 0.1.0\nSystem: Linux 6.8 aarch64\nSignal: SIGSEGV (a bad memory access)\n"
                               "Stack:\n/home/ada/apps/codeman(+0x1234) [0xffff]\n";
    const std::string url = cm::crashIssueUrl("https://github.com/Mr0btain/CodeMan/issues/new", report, "/home/ada");
    CHECK(url.rfind("https://github.com/Mr0btain/CodeMan/issues/new?title=Crash%3A%20SIGSEGV%20%28a%20bad%20memory%20access%29&body=", 0) == 0);
    // The home folder is ~, and nothing is left unencoded
    CHECK(url.find("ada") == std::string::npos);
    CHECK(url.find("~%2Fapps%2Fcodeman") != std::string::npos);
    CHECK(url.find(' ') == std::string::npos);
    CHECK(url.find('\n') == std::string::npos);

    // A long one is cut to fit, from the end, saying so
    std::string longReport = report;
    for (int i = 0; i < 500; ++i)
        longReport += "  #" + std::to_string(i) + " some_function_with_a_long_name(+0xabcdef)\n";
    const std::string cut = cm::crashIssueUrl("https://github.com/Mr0btain/CodeMan/issues/new", longReport, "/home/ada");
    CHECK(cut.size() <= 8000);
    CHECK(cut.find("SIGSEGV") != std::string::npos);
    CHECK(cut.find("cut%20short") != std::string::npos);
    CHECK(cut.find("%23499") == std::string::npos);
}

}
