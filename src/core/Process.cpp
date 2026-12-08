#include "Process.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <atomic>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <cstdint>
#include <mach-o/dyld.h>
#endif
extern char** environ;
#endif

namespace cm {

namespace fs = std::filesystem;

fs::path executableFolder()
{
    std::error_code ec;
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    if (n == 0 || n >= buffer.size())
        return {};
    buffer.resize(n);
    return fs::path(buffer).parent_path();
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0)
        return {};
    const fs::path exe = fs::canonical(buffer.c_str(), ec);
    return ec ? fs::path() : exe.parent_path();
#else
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : exe.parent_path();
#endif
}

std::string findOnPath(std::string_view program)
{
    const fs::path given(program);
    if (given.has_parent_path())
        return fs::exists(given) ? given.string() : std::string();
    const char* path = std::getenv("PATH");
    if (!path)
        return {};
#ifdef _WIN32
    const char separator = ';';
    const std::vector<std::string> suffixes{"", ".exe", ".cmd", ".bat"};
#else
    const char separator = ':';
    const std::vector<std::string> suffixes{""};
#endif
    std::string_view rest(path);
    while (!rest.empty()) {
        const std::size_t end = rest.find(separator);
        const std::string_view dir = rest.substr(0, end);
        for (const std::string& suffix : suffixes) {
            const fs::path candidate = fs::path(dir) / (std::string(program) + suffix);
            std::error_code error;
            if (!dir.empty() && fs::is_regular_file(candidate, error))
                return candidate.string();
        }
        if (end == std::string_view::npos)
            break;
        rest.remove_prefix(end + 1);
    }
    return {};
}

std::unique_ptr<Process> Process::start(const std::vector<std::string>& argv, const std::string& workingDir,
                                       bool mergeErrors, bool tree)
{
    return start(argv, ProcessOptions{.workingDir = workingDir, .mergeErrors = mergeErrors, .tree = tree});
}

namespace {

/** Our environment as NAME=value strings, with [changes] set over it */
std::vector<std::string> environmentWith(const std::vector<std::pair<std::string, std::string>>& changes,
                                         const std::vector<std::string>& ours)
{
    std::vector<std::string> out;
    for (const std::string& entry : ours) {
        const std::string name = entry.substr(0, entry.find('=', 1)); // Windows has "=C:=C:\" entries
        bool replaced = false;
        for (const auto& change : changes)
#ifdef _WIN32
            replaced = replaced || _stricmp(change.first.c_str(), name.c_str()) == 0;
#else
            replaced = replaced || change.first == name;
#endif
        if (!replaced)
            out.push_back(entry);
    }
    // A name given twice: the last one counts
    for (std::size_t i = 0; i < changes.size(); ++i) {
        bool later = false;
        for (std::size_t j = i + 1; j < changes.size(); ++j)
#ifdef _WIN32
            later = later || _stricmp(changes[i].first.c_str(), changes[j].first.c_str()) == 0;
#else
            later = later || changes[i].first == changes[j].first;
#endif
        if (!later)
            out.push_back(changes[i].first + "=" + changes[i].second);
    }
    return out;
}

} // namespace

#ifdef _WIN32

struct Process::Impl {
    PROCESS_INFORMATION info{};
    HANDLE input = nullptr;  // our end of the child's stdin
    HANDLE output = nullptr; // our end of the child's stdout
    HANDLE job = nullptr;    // its tree, when started as one

    ~Impl()
    {
        for (HANDLE handle : {input, output, info.hProcess, info.hThread, job})
            if (handle)
                CloseHandle(handle);
    }
};

namespace {

/** Quotes one argument the way CommandLineToArgvW reads it */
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

std::wstring widen(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size);
    return out;
}

} // namespace

std::unique_ptr<Process> Process::start(const std::vector<std::string>& argv, const ProcessOptions& options)
{
    const std::string& workingDir = options.workingDir;
    const bool mergeErrors = options.mergeErrors;
    const bool tree = options.tree;
    if (argv.empty())
        return nullptr;
    const std::string exe = findOnPath(argv[0]);
    if (exe.empty()) {
        std::fprintf(stderr, "process: %s not found on PATH\n", argv[0].c_str());
        return nullptr;
    }

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childIn = nullptr, ourIn = nullptr, ourOut = nullptr, childOut = nullptr;
    if (!CreatePipe(&childIn, &ourIn, &inherit, 0) || !CreatePipe(&ourOut, &childOut, &inherit, 0)) {
        std::fprintf(stderr, "process: couldn't create pipes\n");
        return nullptr;
    }
    // Our ends stay out of the child
    SetHandleInformation(ourIn, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(ourOut, HANDLE_FLAG_INHERIT, 0);

    std::wstring commandLine = quote(widen(exe));
    for (std::size_t i = 1; i < argv.size(); ++i)
        commandLine += L" " + quote(widen(argv[i]));

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = childIn;
    startup.hStdOutput = childOut;
    startup.hStdError = mergeErrors ? childOut : GetStdHandle(STD_ERROR_HANDLE);

    auto impl = std::make_unique<Impl>();
    const std::wstring dir = widen(workingDir);
    // A tree goes in a job, which it joins before it runs (so before it can start anything)
    if (tree) {
        impl->job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (impl->job)
            SetInformationJobObject(impl->job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    }
    // The environment block: NAME=value\0 ... \0
    std::wstring block;
    if (!options.environment.empty()) {
        std::vector<std::string> ours;
        if (wchar_t* strings = GetEnvironmentStringsW()) {
            for (const wchar_t* p = strings; *p; p += wcslen(p) + 1) {
                const int size = WideCharToMultiByte(CP_UTF8, 0, p, -1, nullptr, 0, nullptr, nullptr);
                std::string entry(std::size_t(size > 0 ? size - 1 : 0), '\0');
                WideCharToMultiByte(CP_UTF8, 0, p, -1, entry.data(), size, nullptr, nullptr);
                ours.push_back(std::move(entry));
            }
            FreeEnvironmentStringsW(strings);
        }
        for (const std::string& entry : environmentWith(options.environment, ours)) {
            block += widen(entry);
            block += L'\0';
        }
        block += L'\0';
    }
    const DWORD flags = CREATE_NO_WINDOW | (impl->job ? CREATE_SUSPENDED : 0) | (block.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT);
    const BOOL ok = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE, flags,
                                   block.empty() ? nullptr : block.data(),
                                   dir.empty() ? nullptr : dir.c_str(), &startup, &impl->info);
    if (ok && impl->job) {
        AssignProcessToJobObject(impl->job, impl->info.hProcess);
        ResumeThread(impl->info.hThread);
    }
    CloseHandle(childIn);
    CloseHandle(childOut);
    if (!ok) {
        std::fprintf(stderr, "process: couldn't start %s (error %lu)\n", exe.c_str(), GetLastError());
        CloseHandle(ourIn);
        CloseHandle(ourOut);
        return nullptr;
    }
    impl->input = ourIn;
    impl->output = ourOut;
    return std::unique_ptr<Process>(new Process(std::move(impl)));
}

bool Process::write(std::string_view data)
{
    while (!data.empty()) {
        DWORD written = 0;
        if (!impl_->input || !WriteFile(impl_->input, data.data(), DWORD(data.size()), &written, nullptr))
            return false;
        data.remove_prefix(written);
    }
    return true;
}

std::size_t Process::read(char* buffer, std::size_t size)
{
    DWORD got = 0;
    if (!ReadFile(impl_->output, buffer, DWORD(size), &got, nullptr))
        return 0;
    return got;
}

void Process::closeInput()
{
    if (impl_->input) {
        CloseHandle(impl_->input);
        impl_->input = nullptr;
    }
}

void Process::stop(int timeoutMs)
{
    closeInput();
    if (WaitForSingleObject(impl_->info.hProcess, DWORD(timeoutMs)) == WAIT_TIMEOUT)
        TerminateProcess(impl_->info.hProcess, 1);
}

void Process::terminate()
{
    if (impl_->job)
        TerminateJobObject(impl_->job, 1);
    else
        TerminateProcess(impl_->info.hProcess, 1);
}

int Process::wait()
{
    WaitForSingleObject(impl_->info.hProcess, INFINITE);
    DWORD code = 0;
    return GetExitCodeProcess(impl_->info.hProcess, &code) ? int(code) : -1;
}

#else

struct Process::Impl {
    pid_t pid = -1;
    int input = -1;
    int output = -1;
    // Reaping it and killing it go one at a time (terminate() comes from another thread): once reaped, its pid can be
    // another process's, which mustn't be killed
    std::mutex reap;
    std::atomic<bool> exited{false};
    int exitCode = -1;
    // Its own process group, when started as a tree
    bool group = false;

    /** Kills it, or its group. Hold [reap] */
    void kill() const { ::kill(group ? -pid : pid, SIGKILL); }

    /** Reaps it, now it has exited (or now, if it has). Hold [reap] */
    void reaped(int status)
    {
        exited = true;
        exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    /** Waits for it to exit without reaping it, so its pid stays its own until reaped under [reap] */
    void waitForExit() const
    {
        siginfo_t info{};
        while (waitid(P_PID, id_t(pid), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {
        }
    }


    ~Impl()
    {
        if (input >= 0)
            ::close(input);
        if (output >= 0)
            ::close(output);
    }
};

std::unique_ptr<Process> Process::start(const std::vector<std::string>& argv, const ProcessOptions& options)
{
    const std::string& workingDir = options.workingDir;
    const bool mergeErrors = options.mergeErrors;
    const bool tree = options.tree;
    if (argv.empty())
        return nullptr;
    const std::string exe = findOnPath(argv[0]);
    if (exe.empty()) {
        std::fprintf(stderr, "process: %s not found on PATH\n", argv[0].c_str());
        return nullptr;
    }
    int toChild[2], fromChild[2];
    if (pipe(toChild) != 0 || pipe(fromChild) != 0) {
        std::fprintf(stderr, "process: couldn't create pipes\n");
        return nullptr;
    }
    // Our ends stay out of the child
    fcntl(toChild[1], F_SETFD, FD_CLOEXEC);
    fcntl(fromChild[0], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, toChild[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fromChild[1], STDOUT_FILENO);
    if (mergeErrors)
        posix_spawn_file_actions_adddup2(&actions, fromChild[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, toChild[0]);
    posix_spawn_file_actions_addclose(&actions, fromChild[1]);

    // posix_spawn has no portable way to set the working directory (addchdir_np is glibc and macOS 10.15+ only), so
    // a shell does it. The arguments go as positional parameters, never through the shell's parser
    std::vector<std::string> args;
    if (!workingDir.empty()) {
        args = {"/bin/sh", "-c", "cd \"$0\" && exec \"$@\"", workingDir, exe};
        args.insert(args.end(), argv.begin() + 1, argv.end());
    } else {
        args = argv;
        args[0] = exe;
    }
    std::vector<char*> cargs;
    for (std::string& arg : args)
        cargs.push_back(arg.data());
    cargs.push_back(nullptr);

    // A tree gets a process group of its own, whose id is its pid
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    bool grouped = false;
#ifdef POSIX_SPAWN_SETSID
    // A session of its own has no controlling terminal, and is a process group of its own too (setpgid would fail)
    if (options.session) {
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID);
        grouped = true;
    }
#endif
    if (tree && !grouped) {
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attributes, 0);
    }
    std::vector<std::string> environment;
    std::vector<char*> cenvironment;
    if (!options.environment.empty()) {
        std::vector<std::string> ours;
        for (char** e = environ; *e; ++e)
            ours.emplace_back(*e);
        environment = environmentWith(options.environment, ours);
        for (std::string& entry : environment)
            cenvironment.push_back(entry.data());
        cenvironment.push_back(nullptr);
    }
    pid_t pid = -1;
    const int error = posix_spawn(&pid, cargs[0], &actions, &attributes, cargs.data(),
                                  cenvironment.empty() ? environ : cenvironment.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    ::close(toChild[0]);
    ::close(fromChild[1]);
    if (error != 0) {
        std::fprintf(stderr, "process: couldn't start %s (errno %d)\n", exe.c_str(), error);
        ::close(toChild[1]);
        ::close(fromChild[0]);
        return nullptr;
    }
    // A server that dies mid-write must not kill us with SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);

    auto impl = std::make_unique<Impl>();
    impl->pid = pid;
    impl->group = tree;
    impl->input = toChild[1];
    impl->output = fromChild[0];
    return std::unique_ptr<Process>(new Process(std::move(impl)));
}

bool Process::write(std::string_view data)
{
    while (!data.empty()) {
        if (impl_->input < 0)
            return false;
        const ssize_t written = ::write(impl_->input, data.data(), data.size());
        if (written < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data.remove_prefix(std::size_t(written));
    }
    return true;
}

std::size_t Process::read(char* buffer, std::size_t size)
{
    for (;;) {
        const ssize_t got = ::read(impl_->output, buffer, size);
        if (got < 0 && errno == EINTR)
            continue;
        return got > 0 ? std::size_t(got) : 0;
    }
}

void Process::closeInput()
{
    if (impl_->input >= 0) {
        ::close(impl_->input);
        impl_->input = -1;
    }
}

void Process::stop(int timeoutMs)
{
    if (impl_->exited || impl_->pid < 0)
        return;
    closeInput();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    int status = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard lock(impl_->reap);
            if (impl_->exited)
                return;
            if (waitpid(impl_->pid, &status, WNOHANG) == impl_->pid) {
                impl_->reaped(status);
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    {
        std::lock_guard lock(impl_->reap);
        if (impl_->exited)
            return;
        impl_->kill();
    }
    impl_->waitForExit();
    std::lock_guard lock(impl_->reap);
    if (!impl_->exited && waitpid(impl_->pid, &status, 0) == impl_->pid)
        impl_->reaped(status);
}

void Process::terminate()
{
    std::lock_guard lock(impl_->reap);
    if (impl_->pid > 0 && !impl_->exited)
        impl_->kill();
}

int Process::wait()
{
    if (impl_->pid < 0)
        return impl_->exitCode;
    if (!impl_->exited)
        impl_->waitForExit();
    std::lock_guard lock(impl_->reap);
    int status = 0;
    if (!impl_->exited) {
        while (waitpid(impl_->pid, &status, 0) < 0 && errno == EINTR) {
        }
        impl_->reaped(status);
    }
    return impl_->exitCode;
}

#endif

Process::Process(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Process::~Process() { stop(); }

} // namespace cm
