#pragma once

// Git through the git executable: CodeMan reads its porcelain output, so whatever git the user has is the one that
// decides (their config, hooks and credentials) and nothing is reimplemented.
//
// Safety: git reads the repository's own .git/config, and some settings there make even `git status` run a command.
// A folder that came as an archive can carry a .git with such a config. core.fsmonitor is turned off on every command
// line; a filter's clean command (which status may run to compare a file) and includes of other config files are
// what repositoryCommands() looks for before git runs. Git LFS's filters are allowed only exactly as `git lfs install`
// writes them. Status ignores submodules, whose own configs aren't checked. HEAD's version of a file is read with
// `git cat-file`, which runs no filters.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

/** How a file differs from HEAD, as the project tree colors it */
enum class GitChange { None, Modified, Added, Deleted, Renamed, Untracked, Ignored, Conflicted };

const char* gitChangeName(GitChange change);

struct GitFileStatus {
    GitChange change = GitChange::None;
    /** git's two letters: the index (staged) and the work tree; '.' for unchanged, '?' untracked, '!' ignored */
    char staged = '.';
    char unstaged = '.';
    /** A rename's or copy's old path */
    std::filesystem::path from;
};

struct GitStatus {
    /** The branch checked out; empty when HEAD is detached (then [head] is the commit) */
    std::string branch;
    /** HEAD's commit; empty before the first commit */
    std::string head;
    std::string upstream;
    int ahead = 0, behind = 0;
    /** By absolute path. An untracked folder is one entry (its path ends without a separator) */
    std::map<std::filesystem::path, GitFileStatus> files;

    /** [path]'s change: its own entry, or an untracked folder it's in */
    GitChange changeOf(const std::filesystem::path& path) const;
    /** What the status bar says: the branch, or the commit's first 8 characters when detached */
    std::string headName() const;
};

/** `git status --porcelain=v2 --branch -z` output, paths made absolute against [root] */
GitStatus parseStatus(std::string_view output, const std::filesystem::path& root);

/** The work tree [path] is in (the folder with .git, a folder or a worktree's file), or empty */
std::filesystem::path findRepository(const std::filesystem::path& path);

/**
 * Settings in the repository's own config (.git/config, config.worktree, a worktree's main config) that would have
 * git run a command while CodeMan reads status: "filter.x.clean", "include.path", ... Empty when there are none.
 * The files are read by [git] itself (git config --file), and one it can't read counts as one
 */
std::vector<std::string> repositoryCommands(const std::string& git, const std::filesystem::path& root);

/** The repository's git folder: [root]/.git itself, or where a worktree's .git file points; empty if neither */
std::filesystem::path gitDir(const std::filesystem::path& root);

struct GitResult {
    int exitCode = -1;
    std::string out;
    /** git couldn't be started at all */
    bool missing = false;
};

class Process;

/**
 * Runs `git [args]` in [root] and waits: its output (stdout; stderr merged in when [errors]). Optional locks are off
 * (so it never blocks the user's own git), and so are core.fsmonitor and paths quoted as octal. The git folder is
 * named (--git-dir, --work-tree) so git uses the one repositoryCommands() and checkRepository() checked. Unless
 * [network] (push, pull, fetch: what the user asks for), git may not reach a remote at all: no transport
 * (protocol.allow=never) and no partial clone's lazy fetch, which would run the repository's ssh or upload-pack
 * commands. [track] gets the process once it starts and null before it's gone, so another thread can stop it. git
 * runs in a session of its own, with no terminal: ssh can't stop to ask for a passphrase on the one CodeMan was
 * started from
 */
GitResult runGit(const std::string& git, const std::filesystem::path& root, const std::vector<std::string>& args,
                 bool errors = false, const std::optional<std::string>& input = std::nullopt, bool network = false,
                 const std::function<void(Process*)>& track = {});

/**
 * Whether git itself will use [root]'s repository as CodeMan would: run without --git-dir, so git's own checks apply
 * (safe.directory: a repository owned by another user is refused), and the git folder it finds must be gitDir(root).
 * Empty if so; otherwise what's wrong, for the user
 */
std::string checkRepository(const std::string& git, const std::filesystem::path& root);

/** [paths] relative to [root], with forward slashes, for git's command line (after "--") */
std::vector<std::string> gitPaths(const std::filesystem::path& root, const std::vector<std::filesystem::path>& paths);

/** The arguments for staging [paths] (new, changed and deleted files alike); no hooks run */
std::vector<std::string> stageArgs(const std::filesystem::path& root, const std::vector<std::filesystem::path>& paths);
/** The arguments for unstaging [paths]; [hasHead] false before the first commit. No hooks run */
std::vector<std::string> unstageArgs(const std::filesystem::path& root, const std::vector<std::filesystem::path>& paths,
                                     bool hasHead);
/**
 * The arguments for a commit whose message comes on stdin. Without [repositoryCommands], the repository's own
 * hooks and signing program don't run: hooks point nowhere and nothing is signed
 */
std::vector<std::string> commitArgs(bool amend, bool repositoryCommands = true);

/**
 * What a commit would run that the repository itself supplies. [fingerprint] gets what they are in full (config
 * values, each hook's path and a hash of its text), so a change to any of them can be asked about again. (not the user's own git config): its hooks
 * ("pre-commit hook", ...), and core.hooksPath, gpg.program or another signing program set in its config. A
 * folder that came as an archive could carry any of them; empty when there are none
 */
std::vector<std::string> commitCommands(const std::string& git, const std::filesystem::path& root,
                                        std::string* fingerprint = nullptr);

/** What CodeMan asks git to do that may run the repository's own commands */
enum class GitOperation { Commit, Checkout, Fetch, Pull, Push };

const char* gitOperationName(GitOperation operation);

struct RepositoryCommands {
    /** "pre-commit hook", "credential.helper", ...; empty when there are none */
    std::vector<std::string> names;
    /** What they are in full (values, each hook's path and a hash of its text), so a change is asked about again */
    std::string fingerprint;
    /**
     * Whether the operation can run without them (withoutCommands()): hooks and signing can be turned off, but not
     * how git reaches a remote (a credential helper, an ssh command) or a merge driver
     */
    bool skippable = true;
};

/**
 * What [operation] would run that the repository itself supplies, not the user's own git config. Every operation:
 * the hooks git would find (any program in its hooks folder) and core.hooksPath, and hooks defined in config
 * (hook.*, which can't be turned off). Commit, Pull (a merge commit) and Push (push.gpgSign): signing programs.
 * Fetch, Pull and Push: credential helpers, core.sshCommand, core.gitProxy, core.askpass,
 * core.alternateRefsCommand, a remote's uploadpack or receivepack, and protocol.*.allow (which could let a remote's
 * address run a command). Pull: merge drivers
 */
RepositoryCommands operationCommands(const std::string& git, const std::filesystem::path& root, GitOperation operation);

/** The arguments that run a command without the repository's hooks and signing programs, put before it */
std::vector<std::string> withoutCommands();

// ---- Branches, history and blame

struct GitBranch {
    /** "main", or "origin/main" for a remote branch */
    std::string name;
    bool remote = false;
    /** Checked out */
    bool current = false;
    /** The branch it tracks ("origin/main"); empty if none */
    std::string upstream;
    /** "ahead 1, behind 2", as git says it; empty when even */
    std::string track;
};

/** `git for-each-ref` output in branchesFormat(); remotes' HEAD aliases left out. Local branches first, by name */
std::vector<GitBranch> parseBranches(std::string_view output);
/** The arguments that list branches, for parseBranches */
std::vector<std::string> branchesArgs();

/** Whether [name] is a branch name git would take (git check-ref-format's rules, checked here) */
bool validBranchName(std::string_view name);
/** Switching to [branch] (local), or to a new local branch tracking [remote] ("origin/x" makes "x") */
std::vector<std::string> switchArgs(const std::string& branch, bool remote = false);
/** A new branch [name] at HEAD (or [from]), switched to */
std::vector<std::string> newBranchArgs(const std::string& name, const std::string& from = {});

struct GitCommit {
    std::string hash;
    std::vector<std::string> parents;
    std::string author;
    std::string email;
    /** Seconds since 1970 */
    std::int64_t time = 0;
    /** Branches and tags here: "HEAD -> main", "origin/main", "tag: v1" */
    std::vector<std::string> refs;
    std::string subject;
};

/** `git log` arguments for [count] commits after skipping [skip], of every branch, remote branch and tag */
std::vector<std::string> logArgs(int count, int skip = 0);
std::vector<GitCommit> parseLog(std::string_view output);

struct GitCommitFile {
    std::filesystem::path path;
    /** A rename's or copy's old path */
    std::filesystem::path from;
    /** M, A, D, R, C, T */
    char letter = 'M';
};

/** The files [commit] changed against its first parent (everything, for a root commit) */
std::vector<std::string> commitFilesArgs(const GitCommit& commit);
/** `git diff-tree --name-status -z` output, paths made absolute against [root] */
std::vector<GitCommitFile> parseCommitFiles(std::string_view output, const std::filesystem::path& root);

struct GitBlameLine {
    /** The commit; empty for a line not committed yet */
    std::string hash;
    std::string author;
    std::int64_t time = 0;
    std::string summary;
};

/** `git blame` for [path]'s text given on stdin (so unsaved edits count), against HEAD */
std::vector<std::string> blameArgs(const std::filesystem::path& root, const std::filesystem::path& path);
/** `git blame --porcelain` output: one entry per line of the text */
std::vector<GitBlameLine> parseBlame(std::string_view output);

/** [path]'s text at [revision] (a commit, "HEAD"); nullopt when it has no such file */
std::optional<std::string> textAt(const std::string& git, const std::filesystem::path& root, const std::string& revision,
                                  const std::filesystem::path& path);

// ---- Fetch, pull and push: the only commands that reach a remote

/** Fetches every remote. Submodules aren't fetched: their configs aren't checked */
std::vector<std::string> fetchArgs();
/** Pulls the current branch from its upstream, merging (or rebasing, if the user's config says) without an editor */
std::vector<std::string> pullArgs();
/** Pushes [branch]; without an upstream, to [remote], and makes that its upstream */
std::vector<std::string> pushArgs(const std::string& branch, const std::string& remote = {});

/** HEAD's text of [path] (absolute, in [root]); nullopt when HEAD has no such file or there's no HEAD */
std::optional<std::string> headText(const std::string& git, const std::filesystem::path& root, const std::filesystem::path& path);
/** The staged (index) text of [path]; nullopt when the index has no such file */
std::optional<std::string> indexText(const std::string& git, const std::filesystem::path& root, const std::filesystem::path& path);

} // namespace cm
