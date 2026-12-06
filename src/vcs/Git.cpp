#include "Git.hpp"

#include "core/Process.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>

namespace cm {

namespace fs = std::filesystem;

const char* gitChangeName(GitChange change)
{
    switch (change) {
    case GitChange::None: return "unchanged";
    case GitChange::Modified: return "modified";
    case GitChange::Added: return "added";
    case GitChange::Deleted: return "deleted";
    case GitChange::Renamed: return "renamed";
    case GitChange::Untracked: return "untracked";
    case GitChange::Ignored: return "ignored";
    case GitChange::Conflicted: return "conflicted";
    }
    return "";
}

namespace {

GitChange changeFromLetters(char x, char y)
{
    if (x == 'A')
        return GitChange::Added;
    if (x == 'D' || y == 'D')
        return GitChange::Deleted;
    if (x == 'R' || x == 'C')
        return GitChange::Renamed;
    if (x == '.' && y == '.')
        return GitChange::None;
    return GitChange::Modified;
}

/** The [n]th space-separated field of [record] and the rest after it */
std::string_view skipFields(std::string_view record, int n)
{
    for (int i = 0; i < n; ++i) {
        const std::size_t space = record.find(' ');
        if (space == std::string_view::npos)
            return {};
        record.remove_prefix(space + 1);
    }
    return record;
}

fs::path absolute(const fs::path& root, std::string_view relative)
{
    std::string p(relative);
    const bool folder = !p.empty() && p.back() == '/';
    if (folder)
        p.pop_back();
    return (root / fs::path(p)).lexically_normal();
}

} // namespace

GitChange GitStatus::changeOf(const fs::path& path) const
{
    const auto it = files.find(path);
    if (it != files.end())
        return it->second.change;
    // In an untracked or ignored folder?
    for (fs::path folder = path.parent_path(); !folder.empty() && folder != folder.parent_path(); folder = folder.parent_path()) {
        const auto f = files.find(folder);
        if (f != files.end() && (f->second.change == GitChange::Untracked || f->second.change == GitChange::Ignored))
            return f->second.change;
    }
    return GitChange::None;
}

std::string GitStatus::headName() const
{
    if (!branch.empty())
        return branch;
    return head.substr(0, 8);
}

GitStatus parseStatus(std::string_view output, const fs::path& root)
{
    GitStatus status;
    std::size_t pos = 0;
    auto next = [&]() -> std::string_view {
        if (pos >= output.size())
            return {};
        std::size_t end = output.find('\0', pos);
        if (end == std::string_view::npos)
            end = output.size();
        const std::string_view record = output.substr(pos, end - pos);
        pos = end + 1;
        return record;
    };
    while (pos < output.size()) {
        const std::string_view record = next();
        if (record.size() < 2)
            continue;
        if (record.rfind("# ", 0) == 0) {
            const std::string_view header = record.substr(2);
            auto value = [&](std::string_view key) -> std::optional<std::string_view> {
                if (header.rfind(key, 0) == 0 && header.size() > key.size() && header[key.size()] == ' ')
                    return header.substr(key.size() + 1);
                return std::nullopt;
            };
            if (auto oid = value("branch.oid"))
                status.head = *oid == "(initial)" ? "" : std::string(*oid);
            else if (auto head = value("branch.head"))
                status.branch = *head == "(detached)" ? "" : std::string(*head);
            else if (auto upstream = value("branch.upstream"))
                status.upstream = std::string(*upstream);
            else if (auto ab = value("branch.ab")) {
                // "+1 -2"
                std::istringstream in{std::string(*ab)};
                std::string a, b;
                in >> a >> b;
                if (a.size() > 1)
                    status.ahead = std::atoi(a.c_str() + 1);
                if (b.size() > 1)
                    status.behind = std::atoi(b.c_str() + 1);
            }
            continue;
        }
        const char kind = record[0];
        GitFileStatus file;
        if (kind == '?' || kind == '!') {
            file.change = kind == '?' ? GitChange::Untracked : GitChange::Ignored;
            file.staged = file.unstaged = kind;
            status.files[absolute(root, record.substr(2))] = file;
        } else if ((kind == '1' || kind == '2' || kind == 'u') && record.size() > 4) {
            file.staged = record[2];
            file.unstaged = record[3];
            // Fields before the path: 1 has 8, 2 has 9 (with the score), u has 10
            const std::string_view path = skipFields(record, kind == '1' ? 8 : kind == '2' ? 9 : 10);
            file.change = kind == 'u' ? GitChange::Conflicted : changeFromLetters(file.staged, file.unstaged);
            if (kind == '2')
                file.from = absolute(root, next()); // the old path is the next record
            if (!path.empty())
                status.files[absolute(root, path)] = file;
        }
    }
    return status;
}

fs::path findRepository(const fs::path& start)
{
    std::error_code ec;
    for (fs::path dir = start; !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / ".git", ec))
            return dir;
        if (dir == dir.parent_path())
            break;
    }
    return {};
}

fs::path gitDir(const fs::path& root)
{
    const fs::path dotGit = root / ".git";
    std::error_code ec;
    if (fs::is_directory(dotGit, ec))
        return dotGit;
    std::ifstream in(dotGit);
    std::string line;
    if (std::getline(in, line) && line.rfind("gitdir:", 0) == 0) {
        std::string dir = line.substr(7);
        dir.erase(0, dir.find_first_not_of(" \t"));
        while (!dir.empty() && (dir.back() == '\r' || dir.back() == ' '))
            dir.pop_back();
        fs::path p(dir);
        return p.is_relative() ? (root / p).lexically_normal() : p;
    }
    return {};
}

namespace {

std::string lower(std::string s)
{
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimmed(std::string s)
{
    s.erase(0, s.find_first_not_of(" \t\r\n"));
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    return s;
}

/**
 * [file]'s settings as git itself reads them (`git config --file --list --null`, which runs nothing and doesn't
 * follow includes), so what's checked is what git would use. nullopt if git can't read it
 */
std::optional<std::vector<std::pair<std::string, std::string>>> readConfig(const std::string& git, const fs::path& file)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::error_code ec;
    if (!fs::exists(file, ec))
        return out;
    std::vector<std::string> argv = {git, "config", "--file", file.string(), "--list", "--null"};
    ProcessOptions options;
    options.environment = {{"LC_ALL", "C"}};
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process)
        return std::nullopt;
    process->closeInput();
    std::string text;
    char buffer[16384];
    for (std::size_t n; (n = process->read(buffer, sizeof(buffer))) > 0;)
        text.append(buffer, n);
    if (process->wait() != 0)
        return std::nullopt;
    // key\nvalue\0, or key\0 for a key with no value
    for (std::size_t pos = 0; pos < text.size();) {
        std::size_t end = text.find('\0', pos);
        if (end == std::string::npos)
            end = text.size();
        const std::string entry = text.substr(pos, end - pos);
        const std::size_t nl = entry.find('\n');
        out.emplace_back(lower(entry.substr(0, nl)), nl == std::string::npos ? "true" : entry.substr(nl + 1));
        pos = end + 1;
    }
    return out;
}

/** Git LFS's own filter settings, exactly as `git lfs install` writes them: nothing added to the command */
bool lfsFilter(const std::string& key, const std::string& value)
{
    return (key == "filter.lfs.clean" && value == "git-lfs clean -- %f") ||
           (key == "filter.lfs.smudge" && value == "git-lfs smudge -- %f") ||
           (key == "filter.lfs.process" && value == "git-lfs filter-process");
}

} // namespace

std::vector<std::string> repositoryCommands(const std::string& git, const fs::path& root)
{
    std::vector<std::string> found;
    const fs::path dir = gitDir(root);
    if (dir.empty())
        return found;
    std::vector<fs::path> files = {dir / "config", dir / "config.worktree"};
    // A worktree's own folder points at the main repository's, whose config applies too
    std::ifstream common(dir / "commondir");
    std::string commonDir;
    if (std::getline(common, commonDir)) {
        fs::path p(trimmed(commonDir));
        files.push_back((p.is_relative() ? dir / p : p).lexically_normal() / "config");
    }
    for (const fs::path& file : files) {
        const auto settings = readConfig(git, file);
        if (!settings) {
            // What git can't read here can't be checked: don't run it
            found.push_back(file.filename().string() + " (unreadable)");
            continue;
        }
        for (const auto& [key, value] : *settings) {
            const auto ends = [&](std::string_view suffix) {
                return key.size() >= suffix.size() && key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
            };
            // core.fsmonitor is overridden on every command line (runGit), so it isn't one. Hooks, pagers, diff
            // drivers and credential helpers don't run for what CodeMan asks of git so far
            bool risky = false;
            if (key.rfind("filter.", 0) == 0 && (ends(".clean") || ends(".smudge") || ends(".process")))
                risky = !lfsFilter(key, value);
            else if (key == "include.path" || key.rfind("includeif.", 0) == 0)
                risky = true; // another file's settings, not looked at here
            if (risky && std::find(found.begin(), found.end(), key) == found.end())
                found.push_back(key);
        }
    }
    return found;
}

GitResult runGit(const std::string& git, const fs::path& root, const std::vector<std::string>& args, bool errors,
                 const std::optional<std::string>& input, bool network)
{
    GitResult result;
    // Paths are paths: a file named ":(glob)x" or "*" means itself, never a pattern
    // log.showSignature off: verifying a signature runs the (repository's) signing program
    std::vector<std::string> argv = {git,  "--no-optional-locks", "--literal-pathspecs", "-c", "core.fsmonitor=false",
                                     "-c", "core.quotePath=false", "-c", "log.showSignature=false"};
    if (!network) {
        argv.push_back("-c");
        argv.push_back("protocol.allow=never");
    }
    // The git folder whose config was checked, named: not one git would find on its own (GIT_DIR, a parent's)
    if (const fs::path dir = gitDir(root); !dir.empty()) {
        argv.push_back("--git-dir=" + dir.string());
        argv.push_back("--work-tree=" + root.string());
    }
    argv.insert(argv.end(), args.begin(), args.end());
    ProcessOptions options;
    options.workingDir = root.string();
    options.mergeErrors = errors;
    // Never ask for anything on a terminal it doesn't have, and speak English for anything parsed
    options.environment = {{"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"}, {"GIT_OPTIONAL_LOCKS", "0"}};
    if (!network)
        options.environment.emplace_back("GIT_NO_LAZY_FETCH", "1");
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process) {
        result.missing = true;
        return result;
    }
    if (input)
        process->write(*input);
    process->closeInput();
    char buffer[65536];
    for (std::size_t n; (n = process->read(buffer, sizeof(buffer))) > 0;)
        result.out.append(buffer, n);
    result.exitCode = process->wait();
    return result;
}

std::string checkRepository(const std::string& git, const fs::path& root)
{
    const fs::path dir = gitDir(root);
    if (dir.empty())
        return "it has no git folder";
    // Not runGit: that names the git folder, which skips git's ownership check
    std::vector<std::string> argv = {git, "-c", "core.fsmonitor=false", "-c", "protocol.allow=never", "rev-parse", "--absolute-git-dir"};
    ProcessOptions options;
    options.workingDir = root.string();
    options.mergeErrors = true;
    options.environment = {{"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"}, {"GIT_NO_LAZY_FETCH", "1"}};
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process)
        return "git couldn't be started";
    process->closeInput();
    std::string out;
    char buffer[4096];
    for (std::size_t n; (n = process->read(buffer, sizeof(buffer))) > 0;)
        out.append(buffer, n);
    const int code = process->wait();
    if (code != 0) {
        if (out.find("dubious ownership") != std::string::npos)
            return "it's owned by someone else (git's safe.directory)";
        return "git can't read it: " + trimmed(out.substr(0, out.find('\n')));
    }
    std::error_code ec;
    const fs::path found = fs::weakly_canonical(fs::path(trimmed(out)), ec);
    if (found != fs::weakly_canonical(dir, ec))
        return "git would use another git folder (" + found.string() + ")";
    return {};
}

std::vector<std::string> gitPaths(const fs::path& root, const std::vector<fs::path>& paths)
{
    std::vector<std::string> out;
    for (const fs::path& path : paths) {
        const fs::path relative = path.lexically_relative(root);
        if (!relative.empty() && *relative.begin() != "..")
            out.push_back(relative.generic_string());
    }
    return out;
}

namespace {

/** Hooks point nowhere: writing the index would otherwise run the repository's post-index-change hook */
std::vector<std::string> noHooks()
{
#ifdef _WIN32
    return {"-c", "core.hooksPath=NUL"};
#else
    return {"-c", "core.hooksPath=/dev/null"};
#endif
}

} // namespace

std::vector<std::string> stageArgs(const fs::path& root, const std::vector<fs::path>& paths)
{
    std::vector<std::string> args = noHooks();
    args.insert(args.end(), {"add", "-A", "--"});
    for (std::string& p : gitPaths(root, paths))
        args.push_back(std::move(p));
    return args;
}

std::vector<std::string> unstageArgs(const fs::path& root, const std::vector<fs::path>& paths, bool hasHead)
{
    // Before the first commit there's nothing to restore from: the files leave the index
    std::vector<std::string> args = noHooks();
    if (hasHead)
        args.insert(args.end(), {"restore", "--staged", "--"});
    else
        args.insert(args.end(), {"rm", "--cached", "-q", "-r", "--"});
    for (std::string& p : gitPaths(root, paths))
        args.push_back(std::move(p));
    return args;
}

std::vector<std::string> commitArgs(bool amend, bool repositoryCommands)
{
    std::vector<std::string> args;
    if (!repositoryCommands) {
        args = noHooks();
        // Nothing signed, and the repository's signing programs replaced by git's defaults all the same
        args.insert(args.end(), {"-c", "commit.gpgSign=false", "-c", "gpg.program=gpg", "-c", "gpg.ssh.program=ssh-keygen",
                                 "-c", "gpg.x509.program=gpgsm", "-c", "gpg.ssh.defaultKeyCommand="});
    }
    args.insert(args.end(), {"commit", "-q", "--cleanup=strip", "-F", "-"});
    if (!repositoryCommands)
        args.push_back("--no-verify");
    if (amend)
        args.push_back("--amend");
    return args;
}

std::vector<std::string> commitCommands(const std::string& git, const fs::path& root, std::string* fingerprint)
{
    std::vector<std::string> found;
    std::string print;
    auto note = [&](const std::string& what, const std::string& detail) {
        found.push_back(what);
        print += what + '\0' + detail + '\0';
    };
    const fs::path dir = gitDir(root);
    if (dir.empty())
        return found;
    std::vector<fs::path> files = {dir / "config", dir / "config.worktree"};
    std::ifstream common(dir / "commondir");
    std::string commonDir;
    if (std::getline(common, commonDir)) {
        fs::path p(trimmed(commonDir));
        p = (p.is_relative() ? dir / p : p).lexically_normal();
        files.push_back(p / "config");
    }
    for (const fs::path& file : files) {
        const auto settings = readConfig(git, file);
        if (!settings) {
            note(file.filename().string() + " (unreadable)", {});
            continue;
        }
        for (const auto& [key, value] : *settings) {
            auto ends = [&](const char* tail) {
                const std::size_t n = std::char_traits<char>::length(tail);
                return key.size() > n && key.compare(key.size() - n, n, tail) == 0;
            };
            // Signing programs (gpg.program, gpg.<format>.program, gpg.ssh.defaultKeyCommand), where hooks are,
            // and hooks defined in config (hook.<name>.command)
            if ((key.rfind("gpg.", 0) == 0 && (ends("program") || ends("command"))) || key == "core.hookspath" ||
                key.rfind("hook.", 0) == 0)
                note(key == "core.hookspath" ? "core.hooksPath" : key, value);
        }
    }
    // The hooks folder git uses (core.hooksPath from any config, or the git folder's), and every program in it:
    // the .sample files git puts there aren't run
    const GitResult where = runGit(git, root, {"rev-parse", "--git-path", "hooks"});
    fs::path hooks = trimmed(where.out);
    if (where.exitCode != 0 || hooks.empty())
        hooks = dir / "hooks";
    else if (hooks.is_relative())
        hooks = root / hooks;
    std::error_code ec;
    std::vector<fs::path> programs;
    for (fs::directory_iterator it(hooks, ec), last; !ec && it != last; it.increment(ec)) {
        const fs::path& file = it->path();
        if (file.extension() == ".sample" || !fs::is_regular_file(file, ec))
            continue;
#ifndef _WIN32
        const fs::perms perms = fs::status(file, ec).permissions();
        if ((perms & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) == fs::perms::none)
            continue;
#endif
        programs.push_back(file);
    }
    std::sort(programs.begin(), programs.end());
    for (const fs::path& file : programs) {
        // What it says, so a changed hook is asked about again
        std::ifstream in(file, std::ios::binary);
        std::string text(std::istreambuf_iterator<char>(in), {});
        std::uint64_t hash = 1469598103934665603ull;
        for (unsigned char c : text)
            hash = (hash ^ c) * 1099511628211ull;
        note(file.filename().string() + " hook", file.string() + ":" + std::to_string(hash));
    }
    if (fingerprint)
        *fingerprint = print;
    return found;
}

std::optional<std::string> indexText(const std::string& git, const fs::path& root, const fs::path& path)
{
    const fs::path relative = path.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..")
        return std::nullopt;
    GitResult r = runGit(git, root, {"cat-file", "blob", ":" + relative.generic_string()}, true);
    if (r.exitCode != 0)
        return std::nullopt;
    return std::move(r.out);
}

std::optional<std::string> headText(const std::string& git, const fs::path& root, const fs::path& path)
{
    const fs::path relative = path.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..")
        return std::nullopt;
    // cat-file gives the blob as committed: no filters, no line-ending conversion. Its "no such path" goes in the
    // output, not CodeMan's stderr, and is thrown away with it
    GitResult r = runGit(git, root, {"cat-file", "blob", "HEAD:" + relative.generic_string()}, true);
    if (r.exitCode != 0)
        return std::nullopt;
    return std::move(r.out);
}

} // namespace cm
