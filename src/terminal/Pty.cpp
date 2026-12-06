#include "Pty.hpp"

#include "core/Process.hpp"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <util.h>
#else
#include <pty.h>
#endif
extern char** environ;
#endif

namespace cm {

namespace fs = std::filesystem;

namespace {

/** Our environment as NAME=value strings, with [extra] set over it (and TERM, COLORTERM, TERM_PROGRAM) */
std::vector<std::string> environmentFor(const std::vector<std::pair<std::string, std::string>>& extra)
{
    std::vector<std::pair<std::string, std::string>> set = {
        {"TERM", "xterm-256color"}, {"COLORTERM", "truecolor"}, {"TERM_PROGRAM", "CodeMan"}};
    for (const auto& [name, value] : extra) {
        bool replaced = false;
        for (auto& [n, v] : set)
            if (n == name) {
                v = value;
                replaced = true;
            }
        if (!replaced)
            set.emplace_back(name, value);
    }
    std::vector<std::string> out;
#ifdef _WIN32
    wchar_t* block = GetEnvironmentStringsW();
    for (const wchar_t* entry = block; entry && *entry; entry += std::wcslen(entry) + 1) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, entry, -1, nullptr, 0, nullptr, nullptr);
        std::string text(std::size_t(std::max(size, 1)) - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, entry, -1, text.data(), size, nullptr, nullptr);
        out.push_back(std::move(text));
    }
    if (block)
        FreeEnvironmentStringsW(block);
#else
    for (char** entry = environ; entry && *entry; ++entry)
        out.emplace_back(*entry);
#endif
    std::erase_if(out, [&](const std::string& entry) {
        const std::string name = entry.substr(0, entry.find('='));
        for (const auto& [n, v] : set)
#ifdef _WIN32
            if (_stricmp(n.c_str(), name.c_str()) == 0)
#else
            if (n == name)
#endif
                return true;
        return false;
    });
    for (const auto& [name, value] : set)
        out.push_back(name + "=" + value);
    return out;
}

} // namespace

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size);
    return out;
}

std::wstring quote(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos)
        return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += c;
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out += c;
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    return out + L"\"";
}

} // namespace

struct Pty::Impl {
    HPCON console = nullptr;
    HANDLE input = nullptr;  // our end of its input
    HANDLE output = nullptr; // our end of its output
    PROCESS_INFORMATION info{};
    std::string startDir;
    std::thread waiter; // closes the console when the program exits, so read() sees the end
    std::mutex closeMutex;
    std::atomic<bool> ended{false};

    void closeConsole()
    {
        std::lock_guard lock(closeMutex);
        if (console) {
            ClosePseudoConsole(console);
            console = nullptr;
        }
    }

    ~Impl()
    {
        if (info.hProcess && WaitForSingleObject(info.hProcess, 0) == WAIT_TIMEOUT)
            TerminateProcess(info.hProcess, 1);
        if (waiter.joinable())
            waiter.join();
        closeConsole();
        for (HANDLE h : {input, output, info.hProcess, info.hThread})
            if (h)
                CloseHandle(h);
    }
};

std::unique_ptr<Pty> Pty::start(const PtyOptions& options, std::string& error)
{
    if (options.argv.empty()) {
        error = "no program to start";
        return nullptr;
    }
    const std::string program = findOnPath(options.argv.front());
    if (program.empty()) {
        error = options.argv.front() + " wasn't found";
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    impl->startDir = options.workingDir;
    HANDLE inputRead = nullptr, outputWrite = nullptr;
    if (!CreatePipe(&inputRead, &impl->input, nullptr, 0) || !CreatePipe(&impl->output, &outputWrite, nullptr, 0)) {
        error = "couldn't make the terminal's pipes";
        return nullptr;
    }
    const COORD size{SHORT(options.cols), SHORT(options.rows)};
    const HRESULT made = CreatePseudoConsole(size, inputRead, outputWrite, 0, &impl->console);
    CloseHandle(inputRead);
    CloseHandle(outputWrite);
    if (FAILED(made)) {
        error = "couldn't make a pseudo console (Windows 10 1809 or later is needed)";
        return nullptr;
    }
    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    std::vector<char> attributes(attributeSize);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeSize) ||
        !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, impl->console,
                                   sizeof(impl->console), nullptr, nullptr)) {
        error = "couldn't attach the pseudo console";
        return nullptr;
    }
    std::wstring commandLine = quote(widen(program));
    for (std::size_t i = 1; i < options.argv.size(); ++i)
        commandLine += L" " + quote(widen(options.argv[i]));
    std::wstring block;
    for (const std::string& entry : environmentFor(options.environment)) {
        block += widen(entry);
        block += L'\0';
    }
    block += L'\0';
    const std::wstring dir = widen(options.workingDir);
    const BOOL ok = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
                                   EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, block.data(),
                                   dir.empty() ? nullptr : dir.c_str(), &startup.StartupInfo, &impl->info);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!ok) {
        error = "couldn't start " + program + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    Impl* raw = impl.get();
    impl->waiter = std::thread([raw] {
        WaitForSingleObject(raw->info.hProcess, INFINITE);
        raw->ended = true;
        raw->closeConsole(); // its output pipe ends once what it wrote is read
    });
    return std::unique_ptr<Pty>(new Pty(std::move(impl)));
}

std::size_t Pty::read(char* buffer, std::size_t size)
{
    DWORD got = 0;
    if (!ReadFile(impl_->output, buffer, DWORD(size), &got, nullptr))
        return 0;
    return got;
}

bool Pty::write(std::string_view data)
{
    while (!data.empty()) {
        DWORD wrote = 0;
        if (!WriteFile(impl_->input, data.data(), DWORD(data.size()), &wrote, nullptr))
            return false;
        data.remove_prefix(wrote);
    }
    return true;
}

void Pty::resize(int rows, int cols)
{
    std::lock_guard lock(impl_->closeMutex);
    if (impl_->console)
        ResizePseudoConsole(impl_->console, COORD{SHORT(cols), SHORT(rows)});
}

int Pty::wait()
{
    WaitForSingleObject(impl_->info.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(impl_->info.hProcess, &code);
    return int(code);
}

void Pty::terminate()
{
    if (!impl_->ended)
        TerminateProcess(impl_->info.hProcess, 1);
    impl_->closeConsole();
}

int Pty::pid() const { return int(impl_->info.dwProcessId); }

fs::path Pty::currentDirectory() const { return impl_->startDir; }

std::vector<std::string> Pty::defaultShell()
{
    for (const char* name : {"pwsh", "powershell"})
        if (const std::string found = findOnPath(name); !found.empty())
            return {found, "-NoLogo"};
    const char* comspec = std::getenv("COMSPEC");
    return {comspec && *comspec ? comspec : "cmd.exe"};
}

#else

struct Pty::Impl {
    int master = -1;
    pid_t pid = -1;
    // Written by terminate(), so a read() waiting on the program returns
    int wake[2] = {-1, -1};
    std::atomic<bool> stopped{false};
    std::mutex waitMutex;
    bool reaped = false;
    int status = 0;
    std::string startDir;

    /** Reaps it, if it has exited ([block]: waits for that) */
    bool reap(bool block)
    {
        std::lock_guard lock(waitMutex);
        if (reaped)
            return true;
        int s = 0;
        pid_t got;
        do
            got = waitpid(pid, &s, block ? 0 : WNOHANG);
        while (got < 0 && errno == EINTR);
        if (got == pid) {
            reaped = true;
            status = s;
        } else if (got < 0) {
            reaped = true; // not ours any more
        }
        return reaped;
    }

    ~Impl()
    {
        if (pid > 0 && !reap(false)) {
            kill(pid, SIGHUP);
            for (int i = 0; i < 50 && !reap(false); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (!reap(false)) {
                kill(pid, SIGKILL);
                reap(true);
            }
        }
        for (int fd : {master, wake[0], wake[1]})
            if (fd >= 0)
                close(fd);
    }
};

std::unique_ptr<Pty> Pty::start(const PtyOptions& options, std::string& error)
{
    if (options.argv.empty()) {
        error = "no program to start";
        return nullptr;
    }
    const std::string program = findOnPath(options.argv.front());
    if (program.empty()) {
        error = options.argv.front() + " wasn't found";
        return nullptr;
    }
    // Everything the child needs is made before the fork: only async-signal-safe calls may follow it
    const std::vector<std::string> environment = environmentFor(options.environment);
    std::vector<char*> envp;
    for (const std::string& entry : environment)
        envp.push_back(const_cast<char*>(entry.c_str()));
    envp.push_back(nullptr);
    std::vector<char*> argv;
    for (const std::string& arg : options.argv)
        argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    const std::string dir = options.workingDir;

    auto impl = std::make_unique<Impl>();
    impl->startDir = dir;
    if (pipe(impl->wake) != 0) {
        error = std::string("couldn't make a pipe: ") + std::strerror(errno);
        return nullptr;
    }
    for (int fd : impl->wake)
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct winsize size {};
    size.ws_row = (unsigned short)std::max(1, options.rows);
    size.ws_col = (unsigned short)std::max(1, options.cols);
    const pid_t pid = forkpty(&impl->master, nullptr, nullptr, &size);
    if (pid < 0) {
        error = std::string("couldn't make a terminal: ") + std::strerror(errno);
        return nullptr;
    }
    if (pid == 0) {
        if (!dir.empty() && chdir(dir.c_str()) != 0) {
            // Stays where CodeMan is
        }
        for (int sig : {SIGPIPE, SIGINT, SIGQUIT, SIGCHLD, SIGTERM, SIGHUP, SIGTSTP, SIGTTIN, SIGTTOU})
            signal(sig, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        execve(program.c_str(), argv.data(), envp.data());
        _exit(127);
    }
    impl->pid = pid;
    fcntl(impl->master, F_SETFD, FD_CLOEXEC);
    return std::unique_ptr<Pty>(new Pty(std::move(impl)));
}

std::size_t Pty::read(char* buffer, std::size_t size)
{
    while (!impl_->stopped) {
        pollfd fds[2] = {{impl_->master, POLLIN, 0}, {impl_->wake[0], POLLIN, 0}};
        const int ready = poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (fds[1].revents)
            return 0;
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t n = ::read(impl_->master, buffer, size);
            if (n > 0)
                return std::size_t(n);
            if (n < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            return 0; // EIO: the program and everything it started closed the terminal
        }
    }
    return 0;
}

bool Pty::write(std::string_view data)
{
    while (!data.empty()) {
        const ssize_t n = ::write(impl_->master, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return false;
        }
        data.remove_prefix(std::size_t(n));
    }
    return true;
}

void Pty::resize(int rows, int cols)
{
    struct winsize size {};
    size.ws_row = (unsigned short)std::max(1, rows);
    size.ws_col = (unsigned short)std::max(1, cols);
    ioctl(impl_->master, TIOCSWINSZ, &size);
}

int Pty::wait()
{
    impl_->reap(true);
    std::lock_guard lock(impl_->waitMutex);
    return WIFEXITED(impl_->status) ? WEXITSTATUS(impl_->status) : -1;
}

void Pty::terminate()
{
    if (!impl_->reap(false))
        kill(impl_->pid, SIGHUP);
    impl_->stopped = true;
    const char byte = 0;
    [[maybe_unused]] const ssize_t n = ::write(impl_->wake[1], &byte, 1);
}

int Pty::pid() const { return int(impl_->pid); }

fs::path Pty::currentDirectory() const
{
    std::error_code ec;
#if defined(__APPLE__)
    proc_vnodepathinfo info{};
    if (proc_pidinfo(impl_->pid, PROC_PIDVNODEPATHINFO, 0, &info, sizeof(info)) == int(sizeof(info)) && info.pvi_cdir.vip_path[0])
        return fs::path(info.pvi_cdir.vip_path);
#else
    const fs::path cwd = fs::read_symlink("/proc/" + std::to_string(impl_->pid) + "/cwd", ec);
    if (!ec && !cwd.empty())
        return cwd;
#endif
    return impl_->startDir;
}

std::vector<std::string> Pty::defaultShell()
{
    std::string shell;
    if (const char* value = std::getenv("SHELL"); value && *value)
        shell = value;
    else if (const passwd* user = getpwuid(getuid()); user && user->pw_shell && *user->pw_shell)
        shell = user->pw_shell;
    else
        shell = "/bin/sh";
#ifdef __APPLE__
    return {shell, "-l"}; // as Terminal.app starts it, so the profile's PATH is there
#else
    return {shell};
#endif
}

#endif

Pty::Pty(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Pty::~Pty() = default;

} // namespace cm
