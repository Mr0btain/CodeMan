#include "core/CrashReports.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace cm {

namespace {

// What the handlers use, set up before any crash: a handler can't allocate or format safely
char gFolder[4096];
char gAbout[2048];
// What an uncaught exception said, from the terminate handler, for the signal handler that follows
char gTerminate[1024];

/** Appends [text] to [buffer] (of [size]), cut to fit; safe in a signal handler */
void append(char* buffer, std::size_t size, const char* text)
{
    std::size_t used = 0;
    while (used < size && buffer[used])
        ++used;
    for (std::size_t i = 0; text[i] && used + 1 < size; ++i)
        buffer[used++] = text[i];
    if (used < size)
        buffer[used] = '\0';
}

/** [value] in [base] (10 or 16), into [out] (24 bytes); safe in a signal handler */
void formatNumber(unsigned long long value, int base, char* out)
{
    char digits[24];
    int n = 0;
    do {
        const int d = int(value % base);
        digits[n++] = char(d < 10 ? '0' + d : 'a' + d - 10);
        value /= base;
    } while (value && n < 23);
    int i = 0;
    while (n)
        out[i++] = digits[--n];
    out[i] = '\0';
}

void terminateHandler()
{
    // An exception nobody caught: say what it was, then abort, which the signal handler reports
    if (std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& e) {
            std::snprintf(gTerminate, sizeof gTerminate, "Uncaught exception: %s", e.what());
        } catch (...) {
            std::snprintf(gTerminate, sizeof gTerminate, "Uncaught exception of an unknown type");
        }
    } else {
        std::snprintf(gTerminate, sizeof gTerminate, "std::terminate called");
    }
    std::abort();
}

#ifdef _WIN32

LONG WINAPI exceptionFilter(EXCEPTION_POINTERS* info)
{
    static volatile LONG entered = 0;
    if (InterlockedExchange(&entered, 1))
        return EXCEPTION_CONTINUE_SEARCH;
    char name[4096];
    std::snprintf(name, sizeof name, "%s\\crash-%llu-%lu.txt", gFolder, (unsigned long long)std::time(nullptr),
                  (unsigned long)GetCurrentProcessId());
    HANDLE file = CreateFileA(name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return EXCEPTION_CONTINUE_SEARCH;
    auto put = [&](const char* text) {
        DWORD written = 0;
        WriteFile(file, text, DWORD(std::strlen(text)), &written, nullptr);
    };
    char line[1024];
    put(gAbout);
    std::snprintf(line, sizeof line, "Exception: 0x%08lx at %p\n",
                  (unsigned long)info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress);
    put(line);
    if (gTerminate[0]) {
        put(gTerminate);
        put("\n");
    }
    put("Stack:\n");
    void* frames[64];
    const USHORT n = CaptureStackBackTrace(0, 64, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        // Each frame as its module and the offset in it, which a build's PDB turns into a line
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(frames[i]), &module))
            GetModuleFileNameA(module, path, sizeof path);
        const char* base = std::strrchr(path, '\\');
        std::snprintf(line, sizeof line, "  #%u %s+0x%llx\n", unsigned(i), base ? base + 1 : path,
                      (unsigned long long)(static_cast<char*>(frames[i]) - reinterpret_cast<char*>(module)));
        put(line);
    }
    CloseHandle(file);
    return EXCEPTION_CONTINUE_SEARCH;
}

void abortHandler(int)
{
    // abort() on Windows raises SIGABRT, not an exception: report it as one
    RaiseException(0xE0000001, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

#else

const char* signalName(int signal)
{
    switch (signal) {
    case SIGSEGV: return "SIGSEGV (a bad memory access)";
    case SIGBUS: return "SIGBUS (a bad memory access)";
    case SIGFPE: return "SIGFPE (an arithmetic error)";
    case SIGILL: return "SIGILL (an illegal instruction)";
    case SIGABRT: return "SIGABRT (aborted)";
    default: return "a signal";
    }
}

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

void signalHandler(int signal, siginfo_t* info, void*)
{
    static volatile sig_atomic_t entered = 0;
    if (entered) {
        // A crash while reporting one: let it go
        ::signal(signal, SIG_DFL);
        raise(signal);
        return;
    }
    entered = 1;

    char name[4200] = "";
    char number[24];
    append(name, sizeof name, gFolder);
    append(name, sizeof name, "/crash-");
    formatNumber((unsigned long long)std::time(nullptr), 10, number);
    append(name, sizeof name, number);
    append(name, sizeof name, "-");
    formatNumber((unsigned long long)getpid(), 10, number);
    append(name, sizeof name, number);
    append(name, sizeof name, ".txt");
    const int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        auto put = [fd](const char* text) {
            std::size_t length = 0;
            while (text[length])
                ++length;
            while (length > 0) {
                const ssize_t written = write(fd, text, length);
                if (written <= 0)
                    return;
                text += written;
                length -= std::size_t(written);
            }
        };
        put(gAbout);
        put("Signal: ");
        put(signalName(signal));
        put("\n");
        // Only for a fault the kernel raised: a signal another process sent has its sender there instead
        if ((signal == SIGSEGV || signal == SIGBUS) && info && info->si_code > 0) {
            formatNumber((unsigned long long)(std::uintptr_t)info->si_addr, 16, number);
            put("Address: 0x");
            put(number);
            put("\n");
        }
        if (gTerminate[0]) {
            put(gTerminate);
            put("\n");
        }
        put("Stack:\n");
        void* frames[64];
        const int n = backtrace(frames, 64);
        backtrace_symbols_fd(frames, n, fd);
        close(fd);
    }
    // On as it would have gone: the default action, so the system sees the crash (a core file, the exit status)
    ::signal(signal, SIG_DFL);
    raise(signal);
}

#endif

} // namespace

void installCrashHandler(const fs::path& folder, const std::string& about)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::snprintf(gFolder, sizeof gFolder, "%s", folder.string().c_str());
    std::snprintf(gAbout, sizeof gAbout, "%s", about.c_str());
    std::set_terminate(terminateHandler);
#ifdef _WIN32
    SetUnhandledExceptionFilter(exceptionFilter);
    std::signal(SIGABRT, abortHandler);
#else
    // Loaded now: the first backtrace() loads libgcc, which mustn't happen inside a handler
    void* frame[1];
    backtrace(frame, 1);
    // A stack of its own, so a stack overflow can still be reported
    static char altStack[64 * 1024];
    stack_t stack{};
    stack.ss_sp = altStack;
    stack.ss_size = sizeof altStack;
    sigaltstack(&stack, nullptr);
    struct sigaction action{};
    action.sa_sigaction = signalHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (int signal : kSignals)
        sigaction(signal, &action, nullptr);
#endif
}

std::string systemDescription()
{
#ifdef _WIN32
    // GetVersionEx lies to programs without a manifest; RtlGetVersion doesn't
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof version;
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (auto get = reinterpret_cast<RtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion")))
            get(&version);
    SYSTEM_INFO system{};
    GetNativeSystemInfo(&system);
    const char* arch = system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64"
                       : system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x64"
                                                                                        : "x86";
    return "Windows " + std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + "." +
           std::to_string(version.dwBuildNumber) + " " + arch;
#else
    utsname name{};
    if (uname(&name) != 0)
        return "unknown";
#ifdef __APPLE__
    return std::string("macOS (Darwin ") + name.release + ") " + name.machine;
#else
    return std::string(name.sysname) + " " + name.release + " " + name.machine;
#endif
#endif
}

std::vector<CrashReport> unseenCrashReports(const fs::path& folder)
{
    std::vector<CrashReport> reports;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        const std::string name = entry.path().filename().string();
        if (!entry.is_regular_file(ec) || name.rfind("crash-", 0) != 0 || name.size() < 10 ||
            name.compare(name.size() - 4, 4, ".txt") != 0 || name.find(".seen.") != std::string::npos)
            continue;
        std::ifstream in(entry.path(), std::ios::binary);
        std::string text(std::istreambuf_iterator<char>(in), {});
        if (text.size() > 256 * 1024)
            text.resize(256 * 1024);
        reports.push_back({entry.path(), std::move(text)});
    }
    // Names hold the time first: newest first is their order backwards, as numbers
    std::sort(reports.begin(), reports.end(), [](const CrashReport& a, const CrashReport& b) {
        const std::string x = a.file.filename().string(), y = b.file.filename().string();
        return x.size() != y.size() ? x.size() > y.size() : x > y;
    });
    return reports;
}

void markCrashReportSeen(const fs::path& file)
{
    std::error_code ec;
    fs::path seen = file;
    seen.replace_extension(".seen.txt");
    fs::rename(file, seen, ec);
    // Keep the newest 10 of them, by when they were written
    std::vector<std::pair<fs::file_time_type, fs::path>> all;
    for (const auto& entry : fs::directory_iterator(file.parent_path(), ec))
        if (entry.path().filename().string().rfind("crash-", 0) == 0 && entry.is_regular_file(ec))
            all.emplace_back(entry.last_write_time(ec), entry.path());
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (std::size_t i = 10; i < all.size(); ++i)
        fs::remove(all[i].second, ec);
}

namespace {

std::string percentEncode(const std::string& text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += char(c);
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

} // namespace

std::string crashIssueUrl(const std::string& issuesUrl, const std::string& report, const std::string& home)
{
    std::string text = report;
    if (home.size() > 1) {
        for (std::size_t at = text.find(home); at != std::string::npos; at = text.find(home, at + 1))
            text.replace(at, home.size(), "~");
    }
    // Under 8,000 characters all told: GitHub refuses longer, and some browsers cut them. The top of the stack
    // matters most, so it's the end that goes
    std::string firstLine;
    if (const std::size_t signal = text.find("Signal: "); signal != std::string::npos)
        firstLine = text.substr(signal + 8, text.find('\n', signal) - signal - 8);
    else if (const std::size_t exception = text.find("Exception: "); exception != std::string::npos)
        firstLine = text.substr(exception + 11, text.find('\n', exception) - exception - 11);
    const std::string intro = "CodeMan crashed. What I was doing:\n\n\n\nThe crash report:\n\n```\n";
    const std::string cut = "\n… (cut short; the whole report is in CodeMan's crashes folder)";
    const std::string prefix = issuesUrl + "?title=" + percentEncode("Crash: " + firstLine) + "&body=";
    auto url = [&](const std::string& body) { return prefix + percentEncode(intro + body + "\n```\n"); };
    std::string result = url(text);
    if (result.size() <= 8000)
        return result;
    // Whole lines, fewer until it fits
    std::size_t keep = text.size();
    while (keep > 0) {
        keep = text.rfind('\n', keep - 1);
        if (keep == std::string::npos)
            keep = 0;
        result = url(text.substr(0, keep) + cut);
        if (result.size() <= 8000)
            return result;
    }
    return url(cut);
}

} // namespace cm
