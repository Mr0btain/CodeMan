#include "Git.hpp"

#include "core/Process.hpp"

#include <algorithm>
#include <cctype>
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

namespace {

/** The repository's git folder: .git itself, or where a worktree's .git file points */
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

std::string lower(std::string s)
{
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimmed(std::string s)
{
    s.erase(0, s.find_first_not_of(" \t\r"));
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
    return s;
}

/** Reads a git config file's keys as "section.subsection.name" = value (lowercase section and name) */
std::vector<std::pair<std::string, std::string>> readConfig(const fs::path& file)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::ifstream in(file);
    std::string line, section;
    while (std::getline(in, line)) {
        line = trimmed(line);
        if (line.empty() || line[0] == '#' || line[0] == ';')
            continue;
        if (line[0] == '[') {
            const std::size_t close = line.find(']');
            std::string header = line.substr(1, close == std::string::npos ? std::string::npos : close - 1);
            // [section "sub"] -> section.sub
            const std::size_t quote = header.find('"');
            if (quote != std::string::npos) {
                std::string name = lower(trimmed(header.substr(0, quote)));
                std::string sub = header.substr(quote + 1);
                if (!sub.empty() && sub.back() == '"')
                    sub.pop_back();
                section = name + "." + sub;
            } else {
                section = lower(trimmed(header)); // [section.sub] (old style) stays as written
            }
            // A key can follow on the same line: [core] fsmonitor = x
            line = close == std::string::npos ? "" : trimmed(line.substr(close + 1));
            if (line.empty())
                continue;
        }
        const std::size_t eq = line.find('=');
        const std::string name = lower(trimmed(line.substr(0, eq)));
        const std::string value = eq == std::string::npos ? "true" : trimmed(line.substr(eq + 1));
        out.emplace_back(section + "." + name, value);
    }
    return out;
}

} // namespace

std::vector<std::string> repositoryCommands(const fs::path& root)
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
        for (const auto& [key, value] : readConfig(file)) {
            const auto ends = [&](std::string_view suffix) {
                return key.size() >= suffix.size() && key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
            };
            // core.fsmonitor is overridden on every command line (runGit), so it isn't one. Hooks, pagers, diff
            // drivers and credential helpers don't run for what CodeMan asks of git so far
            bool risky = false;
            if (key.rfind("filter.", 0) == 0 && (ends(".clean") || ends(".smudge") || ends(".process")))
                risky = !(key.rfind("filter.lfs.", 0) == 0 && value.rfind("git-lfs ", 0) == 0);
            else if (key == "include.path" || key.rfind("includeif.", 0) == 0)
                risky = true; // another file's settings, not looked at here
            if (risky && std::find(found.begin(), found.end(), key) == found.end())
                found.push_back(key);
        }
    }
    return found;
}

GitResult runGit(const std::string& git, const fs::path& root, const std::vector<std::string>& args, bool errors)
{
    GitResult result;
    std::vector<std::string> argv = {git, "--no-optional-locks", "-c", "core.fsmonitor=false", "-c", "core.quotePath=false"};
    argv.insert(argv.end(), args.begin(), args.end());
    ProcessOptions options;
    options.workingDir = root.string();
    options.mergeErrors = errors;
    // Never ask for anything on a terminal it doesn't have, and speak English for anything parsed
    options.environment = {{"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"}, {"GIT_OPTIONAL_LOCKS", "0"}};
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process) {
        result.missing = true;
        return result;
    }
    process->closeInput();
    char buffer[65536];
    for (std::size_t n; (n = process->read(buffer, sizeof(buffer))) > 0;)
        result.out.append(buffer, n);
    result.exitCode = process->wait();
    return result;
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
