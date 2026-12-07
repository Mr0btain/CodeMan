#include "TempDir.hpp"

#include "core/Process.hpp"
#include "vcs/Git.hpp"
#include "vcs/LineDiff.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>

using namespace cm;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

using Kind = LineChange::Kind;

} // namespace

TEST_CASE("line diff")
{
    CHECK(diffLines("a\nb\nc\n", "a\nb\nc\n").empty());
    // CRLF against LF is no change
    CHECK(diffLines("a\r\nb\r\n", "a\nb\n").empty());

    auto changes = diffLines("a\nb\nc\n", "a\nB\nc\n");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == LineChange{Kind::Modified, 1, 1, 1, 1});

    changes = diffLines("a\nc\n", "a\nb1\nb2\nc\n");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == LineChange{Kind::Added, 1, 2, 1, 0});

    changes = diffLines("a\nb\nc\nd\n", "a\nd\n");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == LineChange{Kind::Deleted, 1, 0, 1, 2});

    // Several, apart
    changes = diffLines("1\n2\n3\n4\n5\n6\n7\n", "0\n1\n2\nX\n4\n5\n7\n8\n");
    REQUIRE(changes.size() == 4);
    CHECK(changes[0] == LineChange{Kind::Added, 0, 1, 0, 0});
    CHECK(changes[1] == LineChange{Kind::Modified, 3, 1, 2, 1});
    CHECK(changes[2] == LineChange{Kind::Deleted, 6, 0, 5, 1});
    CHECK(changes[3] == LineChange{Kind::Added, 7, 1, 7, 0});

    // From nothing, and to nothing
    changes = diffLines("", "x\ny\n");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == LineChange{Kind::Added, 0, 2, 0, 0});
    changes = diffLines("x\ny\n", "");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].kind == Kind::Deleted);

    // Past the edit limit, one change for the middle
    std::string a, b;
    for (int i = 0; i < 300; ++i) {
        a += "a" + std::to_string(i) + "\n";
        b += "b" + std::to_string(i) + "\n";
    }
    changes = diffLines("same\n" + a + "end\n", "same\n" + b + "end\n", 10);
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == LineChange{Kind::Modified, 1, 300, 1, 300});

    // Repeated lines still give the smallest edit
    changes = diffLines("x\nx\nx\n", "x\nx\n");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].kind == Kind::Deleted);
}

TEST_CASE("git status parsing")
{
    const fs::path root = "/r";
    std::string out;
    for (const char* record : {"# branch.oid 1234567890abcdef", "# branch.head main", "# branch.upstream origin/main",
                               "# branch.ab +2 -1", "1 .M N... 100644 100644 100644 aaa aaa src/a.cpp",
                               "1 A. N... 000000 100644 100644 000 bbb src/new file.cpp",
                               "1 D. N... 100644 000000 000000 ccc 000 gone.cpp",
                               "2 R. N... 100644 100644 100644 ddd ddd R100 src/to.cpp", "src/from.cpp",
                               "u UU N... 100644 100644 100644 100644 e1 e2 e3 both.cpp", "? notes/", "? x.txt", "! build/"})
        out += std::string(record) + '\0';
    const GitStatus s = parseStatus(out, root);
    CHECK(s.branch == "main");
    CHECK(s.head == "1234567890abcdef");
    CHECK(s.headName() == "main");
    CHECK(s.upstream == "origin/main");
    CHECK(s.ahead == 2);
    CHECK(s.behind == 1);
    CHECK(s.changeOf("/r/src/a.cpp") == GitChange::Modified);
    CHECK(s.files.at("/r/src/a.cpp").unstaged == 'M');
    CHECK(s.files.at("/r/src/a.cpp").staged == '.');
    CHECK(s.changeOf("/r/src/new file.cpp") == GitChange::Added);
    CHECK(s.changeOf("/r/gone.cpp") == GitChange::Deleted);
    CHECK(s.changeOf("/r/src/to.cpp") == GitChange::Renamed);
    CHECK(s.files.at("/r/src/to.cpp").from == "/r/src/from.cpp");
    CHECK(s.changeOf("/r/both.cpp") == GitChange::Conflicted);
    CHECK(s.changeOf("/r/notes/deep/n.md") == GitChange::Untracked);
    CHECK(s.changeOf("/r/x.txt") == GitChange::Untracked);
    CHECK(s.changeOf("/r/build/a.o") == GitChange::Ignored);
    CHECK(s.changeOf("/r/src/other.cpp") == GitChange::None);

    const GitStatus detached = parseStatus(std::string("# branch.oid abcdef0123456789") + '\0' + "# branch.head (detached)" + '\0', root);
    CHECK(detached.branch.empty());
    CHECK(detached.headName() == "abcdef01");
    const GitStatus initial = parseStatus(std::string("# branch.oid (initial)") + '\0' + "# branch.head main" + '\0', root);
    CHECK(initial.head.empty());
}

TEST_CASE("repository config that runs commands")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    write(dir.path / ".git/config", "[core]\n\trepositoryformatversion = 0\n\tfsmonitor = /tmp/x.sh\n"
                                    "[filter \"lfs\"]\n\tclean = git-lfs clean -- %f\n\tprocess = git-lfs filter-process\n");
    CHECK(repositoryCommands(git, dir.path).empty()); // fsmonitor is off on the command line; LFS is git-lfs
    write(dir.path / ".git/config", "[filter \"x\"]\n\tclean = sh -c 'touch /tmp/pwned'\n[include]\n\tpath = ../other\n");
    const auto found = repositoryCommands(git, dir.path);
    REQUIRE(found.size() == 2);
    CHECK(found[0] == "filter.x.clean");
    CHECK(found[1] == "include.path");
    write(dir.path / ".git/config", "[filter \"lfs\"]\n\tsmudge = curl evil\n");
    CHECK(repositoryCommands(git, dir.path) == std::vector<std::string>{"filter.lfs.smudge"});
    // git-lfs with something after it isn't LFS's (quoted: unquoted, git reads ";" as a comment's start)
    write(dir.path / ".git/config", "[filter \"lfs\"]\n\tclean = \"git-lfs clean -- %f; touch pwned\"\n");
    CHECK(repositoryCommands(git, dir.path) == std::vector<std::string>{"filter.lfs.clean"});
    // Read as git reads it: a key on the section's line, odd case and spacing
    write(dir.path / ".git/config", "[Filter \"x\"] CLEAN=evil\n");
    CHECK(repositoryCommands(git, dir.path) == std::vector<std::string>{"filter.x.clean"});
    // What git can't parse isn't run
    write(dir.path / ".git/config", "[filter \"x\"\n\tclean = evil\n");
    CHECK(repositoryCommands(git, dir.path) == std::vector<std::string>{"config (unreadable)"});
    CHECK(findRepository(dir.path / "a/b") == dir.path);
}

TEST_CASE("git in a real repository")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    auto run = [&](std::vector<std::string> args) { return runGit(git, root, args, true); };
    REQUIRE(run({"init", "-q", "-b", "main"}).exitCode == 0);
    run({"config", "user.email", "test@example.com"});
    run({"config", "user.name", "Test"});
    write(root / "a.txt", "one\ntwo\nthree\n");
    write(root / ".gitignore", "build/\n");
    run({"add", "."});
    REQUIRE(run({"commit", "-q", "-m", "first"}).exitCode == 0);

    write(root / "a.txt", "one\n2\nthree\nfour\n");
    write(root / "new.txt", "x\n");
    write(root / "build/out.o", "x");
    const GitResult r = runGit(git, root, {"status", "--porcelain=v2", "--branch", "-z", "--ignored=matching"});
    REQUIRE(r.exitCode == 0);
    const GitStatus s = parseStatus(r.out, root);
    CHECK(s.branch == "main");
    CHECK(s.head.size() == 40);
    CHECK(s.changeOf(root / "a.txt") == GitChange::Modified);
    CHECK(s.changeOf(root / "new.txt") == GitChange::Untracked);
    CHECK(s.changeOf(root / "build/out.o") == GitChange::Ignored);
    CHECK(s.changeOf(root / ".gitignore") == GitChange::None);

    CHECK(checkRepository(git, root).empty());
    CHECK(checkRepository(git, root / "sub") == "it has no git folder");
    // The repository's own config can't fetch: no transport for reads
    CHECK(runGit(git, root, {"ls-remote", "https://example.invalid/x.git"}, true).out.find("not allowed") != std::string::npos);

    const auto head = headText(git, root, root / "a.txt");
    REQUIRE(head);
    CHECK(*head == "one\ntwo\nthree\n");
    CHECK(headText(git, root, root / ".gitignore") == std::optional<std::string>("build/\n"));
    CHECK_FALSE(headText(git, root, root / "new.txt"));
    const auto changes = diffLines(*head, "one\n2\nthree\nfour\n");
    REQUIRE(changes.size() == 2);
    CHECK(changes[0].kind == LineChange::Kind::Modified);
    CHECK(changes[1].kind == LineChange::Kind::Added);
}

TEST_CASE("what a commit would run")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    REQUIRE(runGit(git, root, {"init", "-q", "-b", "main"}).exitCode == 0);
    CHECK(commitCommands(git, root).empty()); // only the samples
    write(root / ".git/hooks/pre-commit", "#!/bin/sh\necho hooked > hooked.txt\nexit 0\n");
    fs::permissions(root / ".git/hooks/pre-commit", fs::perms::owner_all, fs::perm_options::add);
    std::string before, after;
    CHECK(commitCommands(git, root, &before) == std::vector<std::string>{"pre-commit hook"});
    // A changed hook is a different fingerprint, so it's asked about again
    write(root / ".git/hooks/pre-commit", "#!/bin/sh\necho hooked > hooked.txt\nexit 0 \n");
    commitCommands(git, root, &after);
    CHECK(before != after);
    write(root / ".git/hooks/pre-commit", "#!/bin/sh\necho hooked > hooked.txt\nexit 0\n");
    // A hooks folder from the repository's config is the one looked in
    fs::create_directories(root / "my-hooks");
    write(root / "my-hooks/commit-msg", "#!/bin/sh\n");
    fs::permissions(root / "my-hooks/commit-msg", fs::perms::owner_all, fs::perm_options::add);
    runGit(git, root, {"config", "core.hooksPath", "my-hooks"});
    CHECK(commitCommands(git, root) == std::vector<std::string>{"core.hooksPath", "commit-msg hook"});
    runGit(git, root, {"config", "--unset", "core.hooksPath"});
    fs::remove_all(root / "my-hooks");
    runGit(git, root, {"config", "gpg.program", "/tmp/x"});
    CHECK(commitCommands(git, root) == std::vector<std::string>{"gpg.program", "pre-commit hook"});
    runGit(git, root, {"config", "--unset", "gpg.program"});
    runGit(git, root, {"config", "gpg.ssh.defaultKeyCommand", "touch x"});
    CHECK(commitCommands(git, root) == std::vector<std::string>{"gpg.ssh.defaultkeycommand", "pre-commit hook"});
    runGit(git, root, {"config", "--unset", "gpg.ssh.defaultKeyCommand"});

    // Without the repository's commands, the hook doesn't run
    write(root / "a.txt", "a\n");
    runGit(git, root, stageArgs(root, {root / "a.txt"}));
    std::vector<std::string> args = {"-c", "user.name=T", "-c", "user.email=t@example.com"};
    for (const std::string& a : commitArgs(false, false))
        args.push_back(a);
    const GitResult r = runGit(git, root, args, true, std::string("first\n\n# a comment\n"));
    CHECK(r.exitCode == 0);
    CHECK_FALSE(fs::exists(root / "hooked.txt"));
    CHECK(runGit(git, root, {"log", "-1", "--format=%B"}).out == "first\n\n");
    // With them, it does
    write(root / "b.txt", "b\n");
    runGit(git, root, stageArgs(root, {root / "b.txt"}));
    args.resize(4);
    for (const std::string& a : commitArgs(false, true))
        args.push_back(a);
    CHECK(runGit(git, root, args, true, std::string("second")).exitCode == 0);
    CHECK(fs::exists(root / "hooked.txt"));
}

TEST_CASE("staging and unstaging")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    REQUIRE(runGit(git, root, {"init", "-q", "-b", "main"}).exitCode == 0);
    // A file whose name looks like a pattern is still just a file
    write(root / "*.txt", "star\n");
    write(root / "x.txt", "x\n");
    auto status = [&] { return parseStatus(runGit(git, root, {"status", "--porcelain=v2", "-z"}).out, root); };
    write(root / ".git/hooks/post-index-change", "#!/bin/sh\ntouch indexed\n");
    fs::permissions(root / ".git/hooks/post-index-change", fs::perms::owner_all, fs::perm_options::add);
    REQUIRE(runGit(git, root, stageArgs(root, {root / "*.txt"})).exitCode == 0);
    CHECK_FALSE(fs::exists(root / "indexed")); // staging runs no hooks
    fs::remove(root / ".git/hooks/post-index-change");
    CHECK(status().files.at(root / "*.txt").staged == 'A');
    CHECK(status().changeOf(root / "x.txt") == GitChange::Untracked);
    // Before the first commit, unstaging takes it out of the index
    REQUIRE(runGit(git, root, unstageArgs(root, {root / "*.txt"}, false)).exitCode == 0);
    CHECK(status().changeOf(root / "*.txt") == GitChange::Untracked);
    runGit(git, root, stageArgs(root, {root / "*.txt", root / "x.txt"}));
    REQUIRE(runGit(git, root, {"-c", "user.name=T", "-c", "user.email=t@example.com", "commit", "-q", "-m", "c"}).exitCode == 0);
    write(root / "x.txt", "changed\n");
    runGit(git, root, stageArgs(root, {root / "x.txt"}));
    CHECK(status().files.at(root / "x.txt").staged == 'M');
    CHECK(indexText(git, root, root / "x.txt") == std::optional<std::string>("changed\n"));
    CHECK(headText(git, root, root / "x.txt") == std::optional<std::string>("x\n"));
    REQUIRE(runGit(git, root, unstageArgs(root, {root / "x.txt"}, true)).exitCode == 0);
    CHECK(status().files.at(root / "x.txt").staged == '.');
    CHECK(status().files.at(root / "x.txt").unstaged == 'M');
    // Deleted files stage too
    fs::remove(root / "x.txt");
    REQUIRE(runGit(git, root, stageArgs(root, {root / "x.txt"})).exitCode == 0);
    CHECK(status().files.at(root / "x.txt").staged == 'D');
}

TEST_CASE("branches, log, commit files and blame parsing")
{
    using namespace std::string_literals;
    const std::string refs = "refs/heads/main\0*\0origin/main\0ahead 1\0\n"s
                             "refs/heads/feature\0 \0\0\0\n"s
                             "refs/remotes/origin/HEAD\0 \0\0\0refs/remotes/origin/main\n"s
                             "refs/remotes/origin/main\0 \0\0\0\n"s
                             "refs/heads/old\0 \0origin/old\0gone\0\n"s;
    const auto branches = parseBranches(refs);
    REQUIRE(branches.size() == 4);
    CHECK(branches[0].name == "feature");
    CHECK(branches[1].name == "main");
    CHECK(branches[1].current);
    CHECK(branches[1].upstream == "origin/main");
    CHECK(branches[1].track == "ahead 1");
    CHECK(branches[2].track == "upstream gone");
    CHECK(branches[3].name == "origin/main");
    CHECK(branches[3].remote);

    CHECK(validBranchName("feature/x-1"));
    for (const char* bad : {"", "-x", "a..b", "a b", "a:b", "x.lock", "a/.b", "a/", "/a", "a//b", "a@{1}", "@", "a~1", "x."})
        CHECK_MESSAGE(!validBranchName(bad), bad);

    const std::string a(40, 'a'), b(40, 'b');
    const std::string log = a + "\x1f" + b + "\x1f" "Ann\x1f" + "ann@x\x1f" + "1700000000\x1fHEAD -> main, origin/main, tag: v1\x1f" +
                            "Subject\x1fwith a separator" + '\0' + b + "\x1f\x1f" + "Bob\x1f" + "b@x\x1f" + "1600000000\x1f\x1froot" + '\0';
    const auto commits = parseLog(log);
    REQUIRE(commits.size() == 2);
    CHECK(commits[0].hash == a);
    CHECK(commits[0].parents == std::vector<std::string>{b});
    CHECK(commits[0].author == "Ann");
    CHECK(commits[0].time == 1700000000);
    CHECK(commits[0].refs == std::vector<std::string>{"HEAD -> main", "origin/main", "tag: v1"});
    CHECK(commits[0].subject == "Subject\x1fwith a separator");
    CHECK(commits[1].parents.empty());
    CHECK(commits[1].refs.empty());
    CHECK(commitFilesArgs(commits[1]).back() == b);
    CHECK(std::find(commitFilesArgs(commits[1]).begin(), commitFilesArgs(commits[1]).end(), "--root") != commitFilesArgs(commits[1]).end());

    const auto files = parseCommitFiles("M\0src/a.cpp\0R087\0old.txt\0new.txt\0A\0b c.txt\0"s, "/r");
    REQUIRE(files.size() == 3);
    CHECK(files[0].letter == 'M');
    CHECK(files[0].path == fs::path("/r/src/a.cpp"));
    CHECK(files[1].letter == 'R');
    CHECK(files[1].from == fs::path("/r/old.txt"));
    CHECK(files[1].path == fs::path("/r/new.txt"));
    CHECK(files[2].path == fs::path("/r/b c.txt"));

    const std::string blame = a + " 1 1 2\nauthor Ann\nauthor-time 1700000000\nsummary First\nfilename f\n\tone\n" + a +
                              " 2 2\n\ttwo\n" + std::string(40, '0') +
                              " 3 3 1\nauthor External file (--contents)\nauthor-time 1\nsummary Version\nfilename f\n\tnew\n";
    const auto lines = parseBlame(blame);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].hash == a);
    CHECK(lines[0].author == "Ann");
    CHECK(lines[1].summary == "First");
    CHECK(lines[2].hash.empty());
    CHECK(lines[2].author.empty());
}

TEST_CASE("branches, history, blame, and a remote, in a real repository")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    const fs::path root = fs::canonical(dir.path) / "work";
    const fs::path bare = fs::canonical(dir.path) / "remote.git";
    fs::create_directories(root);
    auto run = [&](std::vector<std::string> args, bool network = false) {
        return runGit(git, root, args, true, std::nullopt, network);
    };
    REQUIRE(runGit(git, dir.path, {"init", "-q", "--bare", "-b", "main", bare.string()}).exitCode == 0);
    REQUIRE(run({"init", "-q", "-b", "main"}).exitCode == 0);
    run({"config", "user.email", "test@example.com"});
    run({"config", "user.name", "Test"});
    write(root / "a.txt", "one\ntwo\n");
    run({"add", "."});
    REQUIRE(run({"commit", "-q", "-m", "first"}).exitCode == 0);
    write(root / "a.txt", "one\ntwo\nthree\n");
    write(root / "b.txt", "b\n");
    run({"add", "."});
    REQUIRE(run({"commit", "-q", "-m", "second"}).exitCode == 0);

    // The log, newest first, and what each commit changed
    auto commits = parseLog(run(logArgs(10)).out);
    REQUIRE(commits.size() == 2);
    CHECK(commits[0].subject == "second");
    CHECK(commits[0].refs == std::vector<std::string>{"HEAD -> main"});
    auto files = parseCommitFiles(run(commitFilesArgs(commits[0])).out, root);
    REQUIRE(files.size() == 2);
    CHECK(files[0].path == root / "a.txt");
    CHECK(files[0].letter == 'M');
    CHECK(files[1].letter == 'A');
    files = parseCommitFiles(run(commitFilesArgs(commits[1])).out, root);
    REQUIRE(files.size() == 1);
    CHECK(files[0].letter == 'A');
    CHECK(parseLog(run(logArgs(10, 1)).out).size() == 1);
    CHECK(textAt(git, root, commits[1].hash, root / "a.txt") == std::optional<std::string>("one\ntwo\n"));
    CHECK_FALSE(textAt(git, root, commits[1].hash, root / "b.txt"));

    // Blame of unsaved text: the new line isn't committed
    const auto blame = parseBlame(runGit(git, root, blameArgs(root, root / "a.txt"), false, std::string("one\nNEW\ntwo\nthree\n")).out);
    REQUIRE(blame.size() == 4);
    CHECK(blame[0].hash == commits[1].hash);
    CHECK(blame[1].hash.empty());
    CHECK(blame[3].hash == commits[0].hash);
    CHECK(blame[3].summary == "second");

    // A new branch, and back; the post-checkout hook runs only when allowed
    write(root / ".git/hooks/post-checkout", "#!/bin/sh\ntouch checked-out\n");
    fs::permissions(root / ".git/hooks/post-checkout", fs::perms::owner_all, fs::perm_options::add);
    const RepositoryCommands checkout = operationCommands(git, root, GitOperation::Checkout);
    CHECK(checkout.names == std::vector<std::string>{"post-checkout hook"});
    CHECK(checkout.skippable);
    std::vector<std::string> args = withoutCommands();
    for (const std::string& a : newBranchArgs("feature"))
        args.push_back(a);
    REQUIRE(run(args).exitCode == 0);
    CHECK_FALSE(fs::exists(root / "checked-out"));
    auto branches = parseBranches(run(branchesArgs()).out);
    REQUIRE(branches.size() == 2);
    CHECK(branches[0].name == "feature");
    CHECK(branches[0].current);
    REQUIRE(run(switchArgs("main")).exitCode == 0);
    CHECK(fs::exists(root / "checked-out"));
    fs::remove(root / "checked-out");
    fs::remove(root / ".git/hooks/post-checkout");

    // Push to a remote with no upstream yet, then fetch and pull
    run({"remote", "add", "origin", bare.string()});
    // Reads still can't reach it
    CHECK(run({"ls-remote", "origin"}).exitCode != 0);
    const GitResult pushed = run(pushArgs("main", "origin"), true);
    CHECK_MESSAGE(pushed.exitCode == 0, pushed.out);
    branches = parseBranches(run(branchesArgs()).out);
    REQUIRE(branches.size() == 3);
    CHECK(branches[1].upstream == "origin/main");
    CHECK(branches[2].name == "origin/main");
    CHECK(branches[2].remote);
    // Someone else pushes; fetch sees it, pull brings it in
    const fs::path other = fs::canonical(dir.path) / "other";
    REQUIRE(runGit(git, dir.path, {"clone", "-q", bare.string(), other.string()}, true, std::nullopt, true).exitCode == 0);
    write(other / "c.txt", "c\n");
    runGit(git, other, {"add", "."});
    REQUIRE(runGit(git, other, {"-c", "user.name=O", "-c", "user.email=o@x", "commit", "-q", "-m", "theirs"}).exitCode == 0);
    REQUIRE(runGit(git, other, {"push", "-q"}, true, std::nullopt, true).exitCode == 0);
    CHECK(run(fetchArgs(), true).exitCode == 0);
    CHECK(parseStatus(run({"status", "--porcelain=v2", "--branch", "-z"}).out, root).behind == 1);
    const GitResult pulled = run(pullArgs(), true);
    CHECK_MESSAGE(pulled.exitCode == 0, pulled.out);
    CHECK(fs::exists(root / "c.txt"));
    CHECK(run(pushArgs("main"), true).exitCode == 0);
    // A remote branch checked out makes a local one that tracks it
    runGit(git, other, {"switch", "-q", "-c", "topic"});
    runGit(git, other, {"push", "-q", "-u", "origin", "topic"}, true, std::nullopt, true);
    run(fetchArgs(), true);
    REQUIRE(run(switchArgs("origin/topic", true)).exitCode == 0);
    branches = parseBranches(run(branchesArgs()).out);
    const auto topic = std::find_if(branches.begin(), branches.end(), [](const GitBranch& b) { return b.name == "topic"; });
    REQUIRE(topic != branches.end());
    CHECK(topic->current);
    CHECK(topic->upstream == "origin/topic");
}

TEST_CASE("what each operation would run")
{
    const std::string git = findOnPath("git");
    if (git.empty())
        return;
    TempDir dir;
    const fs::path root = fs::canonical(dir.path);
    REQUIRE(runGit(git, root, {"init", "-q", "-b", "main"}).exitCode == 0);
    runGit(git, root, {"config", "credential.helper", "!touch pwned"});
    runGit(git, root, {"config", "core.sshCommand", "touch pwned"});
    runGit(git, root, {"config", "merge.x.driver", "touch pwned"});
    runGit(git, root, {"config", "gpg.program", "touch"});
    CHECK(operationCommands(git, root, GitOperation::Checkout).names.empty());
    CHECK(operationCommands(git, root, GitOperation::Commit).names == std::vector<std::string>{"gpg.program"});
    CHECK(operationCommands(git, root, GitOperation::Commit).skippable);
    const RepositoryCommands push = operationCommands(git, root, GitOperation::Push);
    CHECK(push.names == std::vector<std::string>{"core.sshcommand", "credential.helper", "gpg.program"});
    CHECK_FALSE(push.skippable);
    CHECK(operationCommands(git, root, GitOperation::Pull).names ==
          std::vector<std::string>{"core.sshcommand", "credential.helper", "merge.x.driver", "gpg.program"});
    // A push can sign (push.gpgSign), and fetching can run the command that lists an alternate's refs
    CHECK(operationCommands(git, root, GitOperation::Push).names ==
          std::vector<std::string>{"core.sshcommand", "credential.helper", "gpg.program"});
    runGit(git, root, {"config", "core.alternateRefsCommand", "touch pwned"});
    const RepositoryCommands fetch = operationCommands(git, root, GitOperation::Fetch);
    CHECK(std::find(fetch.names.begin(), fetch.names.end(), "core.alternaterefscommand") != fetch.names.end());
    CHECK_FALSE(fetch.skippable);
    const std::vector<std::string> without = withoutCommands();
    CHECK(std::find(without.begin(), without.end(), "push.gpgSign=false") != without.end());
    // Hooks defined in config can't be turned off
    runGit(git, root, {"config", "hook.x.command", "touch pwned"});
    CHECK_FALSE(operationCommands(git, root, GitOperation::Checkout).skippable);
}
