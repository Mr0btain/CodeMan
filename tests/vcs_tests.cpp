#include "TempDir.hpp"

#include "core/Process.hpp"
#include "vcs/Git.hpp"
#include "vcs/LineDiff.hpp"

#include <doctest/doctest.h>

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
