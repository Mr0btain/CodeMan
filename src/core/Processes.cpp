#include "Processes.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <unistd.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cm {

namespace fs = std::filesystem;

#ifdef _WIN32

namespace {

std::string narrow(const wchar_t* text, int length = -1)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(std::size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), size, nullptr, nullptr);
    if (length < 0 && !out.empty() && out.back() == '\0')
        out.pop_back();
    return out;
}

} // namespace

std::vector<ProcessInfo> runningProcesses()
{
    std::vector<ProcessInfo> out;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return out;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    const DWORD self = GetCurrentProcessId();
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == 0 || entry.th32ProcessID == self)
            continue;
        // What we can't open (another user's, a protected one) can't be debugged either
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!process)
            continue;
        wchar_t path[32768];
        DWORD size = DWORD(std::size(path));
        ProcessInfo info;
        info.pid = int(entry.th32ProcessID);
        info.name = narrow(entry.szExeFile);
        if (QueryFullProcessImageNameW(process, 0, path, &size))
            info.executable = fs::path(std::wstring(path, size));
        CloseHandle(process);
        info.command = info.executable.empty() ? info.name : info.executable.string();
        out.push_back(std::move(info));
    }
    CloseHandle(snapshot);
    std::sort(out.begin(), out.end(), [](const ProcessInfo& a, const ProcessInfo& b) { return a.pid > b.pid; });
    return out;
}

std::string attachRestriction() { return {}; }

#elif defined(__APPLE__)

std::vector<ProcessInfo> runningProcesses()
{
    std::vector<ProcessInfo> out;
    const int count = proc_listallpids(nullptr, 0);
    if (count <= 0)
        return out;
    std::vector<pid_t> pids(std::size_t(count) + 64);
    const int found = proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t)));
    const uid_t me = getuid();
    const pid_t self = getpid();
    for (int i = 0; i < found; ++i) {
        const pid_t pid = pids[std::size_t(i)];
        if (pid <= 0 || pid == self)
            continue;
        proc_bsdinfo bsd{};
        if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bsd, sizeof(bsd)) != int(sizeof(bsd)) || bsd.pbi_uid != me)
            continue;
        ProcessInfo info;
        info.pid = int(pid);
        char name[2 * MAXCOMLEN + 1] = {};
        proc_name(pid, name, sizeof(name));
        info.name = name[0] ? name : bsd.pbi_comm;
        char path[PROC_PIDPATHINFO_MAXSIZE] = {};
        if (proc_pidpath(pid, path, sizeof(path)) > 0)
            info.executable = path;
        info.command = info.executable.empty() ? info.name : info.executable.string();
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const ProcessInfo& a, const ProcessInfo& b) { return a.pid > b.pid; });
    return out;
}

std::string attachRestriction() { return {}; }

#else

namespace {

std::string readAll(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

std::vector<ProcessInfo> runningProcesses()
{
    std::vector<ProcessInfo> out;
    const uid_t me = getuid();
    const int self = int(getpid());
    std::error_code ec;
    for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string id = it->path().filename().string();
        if (id.empty() || !std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; }))
            continue;
        struct stat st {};
        if (stat(it->path().c_str(), &st) != 0 || st.st_uid != me)
            continue;
        const int pid = std::stoi(id);
        if (pid == self)
            continue;
        // Kernel threads have no command line
        std::string command = readAll(it->path() / "cmdline");
        if (command.empty())
            continue;
        while (!command.empty() && command.back() == '\0')
            command.pop_back();
        std::replace(command.begin(), command.end(), '\0', ' ');
        ProcessInfo info;
        info.pid = pid;
        info.name = readAll(it->path() / "comm");
        while (!info.name.empty() && (info.name.back() == '\n' || info.name.back() == '\r'))
            info.name.pop_back();
        info.command = std::move(command);
        std::error_code linkError;
        const fs::path exe = fs::read_symlink(it->path() / "exe", linkError);
        if (!linkError)
            info.executable = exe;
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const ProcessInfo& a, const ProcessInfo& b) { return a.pid > b.pid; });
    return out;
}

std::string attachRestriction()
{
    std::string scope = readAll("/proc/sys/kernel/yama/ptrace_scope");
    while (!scope.empty() && (scope.back() == '\n' || scope.back() == ' '))
        scope.pop_back();
    if (scope.empty() || scope == "0")
        return {};
    if (scope == "1")
        return "Linux lets a debugger attach only to the programs it started (kernel.yama.ptrace_scope is 1). Allow "
               "it with sudo sysctl kernel.yama.ptrace_scope=0, or have the program call "
               "prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY).";
    return "Linux doesn't let a debugger attach to running programs here (kernel.yama.ptrace_scope is " + scope + ").";
}

#endif

} // namespace cm
