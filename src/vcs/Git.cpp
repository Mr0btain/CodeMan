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
                 const std::optional<std::string>& input, bool network, const std::function<void(Process*)>& track)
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
    // No editor either (":" is git's own "don't start one"): a merge or a rebase goes ahead with git's message
    options.environment = {{"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"},  {"GIT_OPTIONAL_LOCKS", "0"},
                           {"GIT_EDITOR", ":"},          {"GIT_SEQUENCE_EDITOR", ":"}, {"GIT_MERGE_AUTOEDIT", "no"}};
    if (!network)
        options.environment.emplace_back("GIT_NO_LAZY_FETCH", "1");
    // No terminal to ask on (ssh's passphrase), and stopping it stops what it started (ssh)
    options.session = true;
    options.tree = true;
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process) {
        result.missing = true;
        return result;
    }
    if (track)
        track(process.get());
    if (input)
        process->write(*input);
    process->closeInput();
    char buffer[65536];
    for (std::size_t n; (n = process->read(buffer, sizeof(buffer))) > 0;)
        result.out.append(buffer, n);
    result.exitCode = process->wait();
    if (track)
        track(nullptr);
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
    if (!repositoryCommands)
        args = withoutCommands();
    args.insert(args.end(), {"commit", "-q", "--cleanup=strip", "-F", "-"});
    if (!repositoryCommands)
        args.push_back("--no-verify");
    if (amend)
        args.push_back("--amend");
    return args;
}

std::vector<std::string> withoutCommands()
{
    std::vector<std::string> args = noHooks();
    // Nothing signed, and the repository's signing programs replaced by git's defaults all the same
    args.insert(args.end(), {"-c", "commit.gpgSign=false", "-c", "tag.gpgSign=false", "-c", "push.gpgSign=false", "-c", "gpg.program=gpg", "-c",
                             "gpg.ssh.program=ssh-keygen", "-c", "gpg.x509.program=gpgsm", "-c", "gpg.ssh.defaultKeyCommand="});
    return args;
}

const char* gitOperationName(GitOperation operation)
{
    switch (operation) {
    case GitOperation::Commit: return "Commit";
    case GitOperation::Checkout: return "Checkout";
    case GitOperation::Fetch: return "Fetch";
    case GitOperation::Pull: return "Pull";
    case GitOperation::Push: return "Push";
    }
    return "";
}

RepositoryCommands operationCommands(const std::string& git, const fs::path& root, GitOperation operation)
{
    RepositoryCommands found;
    auto note = [&](const std::string& what, const std::string& detail, bool skippable) {
        found.names.push_back(what);
        found.fingerprint += what + '\0' + detail + '\0';
        found.skippable = found.skippable && skippable;
    };
    const fs::path dir = gitDir(root);
    if (dir.empty())
        return found;
    // A merge commit is signed if the config says; so is a push, with push.gpgSign
    const bool signs = operation == GitOperation::Commit || operation == GitOperation::Pull || operation == GitOperation::Push;
    const bool network = operation == GitOperation::Fetch || operation == GitOperation::Pull || operation == GitOperation::Push;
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
            note(file.filename().string() + " (unreadable)", {}, false);
            continue;
        }
        for (const auto& [key, value] : *settings) {
            auto starts = [&](const char* head) { return key.rfind(head, 0) == 0; };
            auto ends = [&](const char* tail) {
                const std::size_t n = std::char_traits<char>::length(tail);
                return key.size() > n && key.compare(key.size() - n, n, tail) == 0;
            };
            if (key == "core.hookspath")
                note("core.hooksPath", value, true);
            else if (starts("hook."))
                note(key, value, false); // hooks defined in config: no setting turns them all off
            else if (signs && starts("gpg.") && (ends("program") || ends("command")))
                note(key, value, true);
            else if (network && ((starts("credential.") && ends(".helper")) || key == "core.sshcommand" ||
                                 key == "core.gitproxy" || key == "core.askpass" || key == "core.alternaterefscommand" ||
                                 (starts("remote.") && (ends(".uploadpack") || ends(".receivepack"))) ||
                                 (starts("protocol.") && ends("allow"))))
                note(key, value, false); // how git reaches the remote: there's no going without it
            else if (operation == GitOperation::Pull && starts("merge.") && ends(".driver"))
                note(key, value, false);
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
        note(file.filename().string() + " hook", file.string() + ":" + std::to_string(hash), true);
    }
    return found;
}

std::vector<std::string> commitCommands(const std::string& git, const fs::path& root, std::string* fingerprint)
{
    RepositoryCommands found = operationCommands(git, root, GitOperation::Commit);
    if (fingerprint)
        *fingerprint = std::move(found.fingerprint);
    return std::move(found.names);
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

// ---- Branches, history and blame

namespace {

std::vector<std::string_view> split(std::string_view text, char separator)
{
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    for (;;) {
        const std::size_t end = text.find(separator, pos);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(pos));
            return parts;
        }
        parts.push_back(text.substr(pos, end - pos));
        pos = end + 1;
    }
}

std::int64_t toInt(std::string_view text)
{
    std::int64_t n = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            break;
        n = n * 10 + (c - '0');
    }
    return n;
}

} // namespace

std::vector<std::string> branchesArgs()
{
    // Ref names can't hold a newline or a NUL, so each line is one ref and NUL separates its fields
    return {"for-each-ref", "--format=%(refname)%00%(HEAD)%00%(upstream:short)%00%(upstream:track,nobracket)%00%(symref)",
            "refs/heads", "refs/remotes"};
}

std::vector<GitBranch> parseBranches(std::string_view output)
{
    std::vector<GitBranch> local, remote;
    for (std::string_view line : split(output, '\n')) {
        const std::vector<std::string_view> f = split(line, '\0');
        if (f.size() < 5 || !f[4].empty()) // a symbolic ref: origin/HEAD
            continue;
        GitBranch branch;
        if (f[0].rfind("refs/heads/", 0) == 0) {
            branch.name = std::string(f[0].substr(11));
        } else if (f[0].rfind("refs/remotes/", 0) == 0) {
            branch.name = std::string(f[0].substr(13));
            branch.remote = true;
        } else {
            continue;
        }
        branch.current = f[1] == "*";
        branch.upstream = std::string(f[2]);
        branch.track = f[3] == "gone" ? "upstream gone" : std::string(f[3]);
        (branch.remote ? remote : local).push_back(std::move(branch));
    }
    auto byName = [](const GitBranch& a, const GitBranch& b) { return a.name < b.name; };
    std::sort(local.begin(), local.end(), byName);
    std::sort(remote.begin(), remote.end(), byName);
    local.insert(local.end(), std::make_move_iterator(remote.begin()), std::make_move_iterator(remote.end()));
    return local;
}

bool validBranchName(std::string_view name)
{
    // git check-ref-format's rules for refs/heads/<name>, and not an option: no leading '-'
    if (name.empty() || name == "@" || name.front() == '-' || name.front() == '/' || name.back() == '/' ||
        name.back() == '.' || name == "HEAD")
        return false;
    if (name.find("..") != std::string_view::npos || name.find("@{") != std::string_view::npos ||
        name.find("//") != std::string_view::npos)
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f || c == ' ' || c == '~' || c == '^' || c == ':' || c == '?' || c == '*' || c == '[' ||
            c == '\\')
            return false;
    for (std::string_view part : split(name, '/')) {
        if (part.empty() || part.front() == '.')
            return false;
        if (part.size() >= 5 && part.substr(part.size() - 5) == ".lock")
            return false;
    }
    return true;
}

std::vector<std::string> switchArgs(const std::string& branch, bool remote)
{
    // Submodules stay as they are: their own configs and hooks aren't checked
    if (remote)
        return {"switch", "--no-recurse-submodules", "--track", branch};
    return {"switch", "--no-recurse-submodules", "--no-guess", branch};
}

std::vector<std::string> newBranchArgs(const std::string& name, const std::string& from)
{
    std::vector<std::string> args = {"switch", "--no-recurse-submodules", "-c", name};
    if (!from.empty())
        args.push_back(from);
    return args;
}

std::vector<std::string> logArgs(int count, int skip)
{
    std::vector<std::string> args = {"log", "-z", "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%D%x1f%s",
                                     "--max-count=" + std::to_string(count)};
    if (skip > 0)
        args.push_back("--skip=" + std::to_string(skip));
    args.insert(args.end(), {"--branches", "--remotes", "--tags", "HEAD", "--"});
    return args;
}

std::vector<GitCommit> parseLog(std::string_view output)
{
    std::vector<GitCommit> commits;
    for (std::string_view record : split(output, '\0')) {
        while (!record.empty() && record.front() == '\n')
            record.remove_prefix(1);
        const std::vector<std::string_view> f = split(record, '\x1f');
        if (f.size() < 7 || f[0].size() < 7)
            continue;
        GitCommit commit;
        commit.hash = std::string(f[0]);
        for (std::string_view parent : split(f[1], ' '))
            if (!parent.empty())
                commit.parents.emplace_back(parent);
        commit.author = std::string(f[2]);
        commit.email = std::string(f[3]);
        commit.time = toInt(f[4]);
        for (std::string_view ref : split(f[5], ',')) {
            while (!ref.empty() && ref.front() == ' ')
                ref.remove_prefix(1);
            if (!ref.empty())
                commit.refs.emplace_back(ref);
        }
        // The subject is last, so a 0x1f in it stays in it
        commit.subject = std::string(record.substr(std::size_t(f[6].data() - record.data())));
        commits.push_back(std::move(commit));
    }
    return commits;
}

std::vector<std::string> commitFilesArgs(const GitCommit& commit)
{
    std::vector<std::string> args = {"diff-tree", "--no-commit-id", "-r", "-z", "--name-status", "-M", "--no-ext-diff",
                                     "--no-textconv"};
    if (commit.parents.empty()) {
        args.push_back("--root");
    } else {
        args.push_back(commit.parents[0]);
    }
    args.push_back(commit.hash);
    return args;
}

std::vector<GitCommitFile> parseCommitFiles(std::string_view output, const fs::path& root)
{
    std::vector<GitCommitFile> files;
    const std::vector<std::string_view> f = split(output, '\0');
    for (std::size_t i = 0; i + 1 < f.size();) {
        const std::string_view status = f[i];
        if (status.empty()) {
            ++i;
            continue;
        }
        GitCommitFile file;
        file.letter = status[0];
        if ((file.letter == 'R' || file.letter == 'C') && i + 2 < f.size()) {
            file.from = absolute(root, f[i + 1]);
            file.path = absolute(root, f[i + 2]);
            i += 3;
        } else {
            file.path = absolute(root, f[i + 1]);
            i += 2;
        }
        files.push_back(std::move(file));
    }
    return files;
}

std::vector<std::string> blameArgs(const fs::path& root, const fs::path& path)
{
    std::vector<std::string> args = {"blame", "--porcelain", "--no-textconv", "--contents", "-", "--"};
    for (std::string& p : gitPaths(root, {path}))
        args.push_back(std::move(p));
    return args;
}

std::vector<GitBlameLine> parseBlame(std::string_view output)
{
    std::vector<GitBlameLine> lines;
    std::map<std::string, GitBlameLine, std::less<>> commits;
    GitBlameLine* current = nullptr;
    for (std::string_view line : split(output, '\n')) {
        if (line.empty())
            continue;
        if (line.front() == '\t') {
            if (current)
                lines.push_back(*current);
            continue;
        }
        const std::size_t space = line.find(' ');
        const std::string_view first = line.substr(0, space);
        if (first.size() == 40 && first.find_first_not_of("0123456789abcdef") == std::string_view::npos) {
            GitBlameLine& entry = commits[std::string(first)];
            if (entry.hash.empty() && first.find_first_not_of('0') != std::string_view::npos)
                entry.hash = std::string(first);
            current = &entry;
            continue;
        }
        if (!current || space == std::string_view::npos)
            continue;
        const std::string_view value = line.substr(space + 1);
        if (first == "author")
            current->author = std::string(value);
        else if (first == "author-time")
            current->time = toInt(value);
        else if (first == "summary")
            current->summary = std::string(value);
    }
    // Lines not committed yet have no author worth showing
    for (GitBlameLine& line : lines)
        if (line.hash.empty()) {
            line.author.clear();
            line.summary.clear();
        }
    return lines;
}

std::optional<std::string> textAt(const std::string& git, const fs::path& root, const std::string& revision, const fs::path& path)
{
    const fs::path relative = path.lexically_relative(root);
    if (relative.empty() || *relative.begin() == ".." || revision.empty() || revision.front() == '-')
        return std::nullopt;
    GitResult r = runGit(git, root, {"cat-file", "blob", revision + ":" + relative.generic_string()}, true);
    if (r.exitCode != 0)
        return std::nullopt;
    return std::move(r.out);
}

// ---- Fetch, pull and push

std::vector<std::string> fetchArgs()
{
    return {"fetch", "--all", "--prune", "--no-recurse-submodules"};
}

std::vector<std::string> pullArgs()
{
    return {"pull", "--no-edit", "--no-recurse-submodules"};
}

std::vector<std::string> pushArgs(const std::string& branch, const std::string& remote)
{
    std::vector<std::string> args = {"push", "--recurse-submodules=no"};
    if (!remote.empty())
        args.insert(args.end(), {"-u", remote, branch});
    return args;
}

} // namespace cm
