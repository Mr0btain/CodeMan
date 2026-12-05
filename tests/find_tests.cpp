#include "TempDir.hpp"
#include "project/FindInFiles.hpp"
#include "project/GitIgnore.hpp"

#include <doctest/doctest.h>

#include <condition_variable>
#include <mutex>

using cm::GitIgnore;

TEST_CASE("git wildcards")
{
    CHECK(cm::gitGlobMatch("*.o", "main.o"));
    CHECK_FALSE(cm::gitGlobMatch("*.o", "src/main.o"));
    CHECK(cm::gitGlobMatch("**/gen/*.h", "a/b/gen/x.h"));
    CHECK(cm::gitGlobMatch("**/gen/*.h", "gen/x.h"));
    CHECK(cm::gitGlobMatch("docs/**", "docs/a/b.md"));
    CHECK(cm::gitGlobMatch("a/**/b", "a/b"));
    CHECK(cm::gitGlobMatch("a/**/b", "a/x/y/b"));
    CHECK(cm::gitGlobMatch("file[0-9].txt", "file7.txt"));
    CHECK_FALSE(cm::gitGlobMatch("file[!0-9].txt", "file7.txt"));
    CHECK(cm::gitGlobMatch("?.c", "a.c"));
}

TEST_CASE(".gitignore rules: names, anchors, folders only, negation and nesting")
{
    GitIgnore ignore;
    ignore.add("# build output\nbuild/\n*.log\n!keep.log\n/root-only.txt\nsrc/gen/\n", "");
    ignore.add("local.cfg\n", "sub");
    CHECK(ignore.ignored("build", true));
    CHECK_FALSE(ignore.ignored("build", false)); // a file named build isn't a folder
    CHECK(ignore.ignored("a/b/debug.log", false));
    CHECK_FALSE(ignore.ignored("a/keep.log", false));
    CHECK(ignore.ignored("root-only.txt", false));
    CHECK_FALSE(ignore.ignored("a/root-only.txt", false));
    CHECK(ignore.ignored("src/gen", true));
    CHECK_FALSE(ignore.ignored("other/src/gen", true));
    CHECK(ignore.ignored("sub/local.cfg", false));
    CHECK(ignore.ignored("sub/deeper/local.cfg", false));
    CHECK_FALSE(ignore.ignored("local.cfg", false));
}

TEST_CASE("file masks")
{
    CHECK(cm::FindInFiles::maskAllows("", "x.txt"));
    CHECK(cm::FindInFiles::maskAllows("*.cpp, *.h", "a.h"));
    CHECK_FALSE(cm::FindInFiles::maskAllows("*.cpp, *.h", "a.txt"));
    CHECK_FALSE(cm::FindInFiles::maskAllows("*.h, !*.pb.h", "x.pb.h"));
    CHECK(cm::FindInFiles::maskAllows("!*.md", "a.cpp"));
}

TEST_CASE("searching text reports lines and columns")
{
    auto matcher = cm::Matcher::compile({"needle"});
    const auto found = cm::FindInFiles::searchText(*matcher, "hay\r\n  needle x needle\nneedle", 10);
    REQUIRE(found.size() == 3);
    CHECK(found[0].line == 1);
    CHECK(found[0].column == 2);
    CHECK(found[0].lineText == "  needle x needle");
    CHECK(found[1].column == 11);
    CHECK(found[2].line == 2);
    CHECK(found[2].offset == 23);
}

TEST_CASE("find in files skips ignored and excluded paths and searches open editors' text")
{
    TempDir dir;
    dir.write(".gitignore", "out/\n");
    dir.write("a.cpp", "int needle = 1;\n");
    dir.write("b.h", "// needle\n// needle\n");
    dir.write("out/gen.cpp", "needle\n");
    dir.write("node_modules/x.js", "needle\n");
    const auto open = dir.write("c.txt", "nothing here\n");

    cm::FindInFilesOptions options;
    options.excludes = cm::Excludes({"node_modules"});
    cm::TextBuffer edited("unsaved needle\n");
    options.openFiles.emplace(open.lexically_normal(), edited.snapshot());

    std::mutex mutex;
    std::condition_variable finished;
    bool done = false;
    std::vector<cm::FileMatches> results;
    cm::FindInFilesSummary summary;
    cm::FindInFiles search;
    search.start(dir.path, cm::Matcher::compile({"needle"}), options,
                 [&](std::vector<cm::FileMatches> batch) {
                     std::lock_guard lock(mutex);
                     for (auto& r : batch)
                         results.push_back(std::move(r));
                 },
                 [&](cm::FindInFilesSummary s) {
                     std::lock_guard lock(mutex);
                     summary = s;
                     done = true;
                     finished.notify_all();
                 });
    std::unique_lock lock(mutex);
    finished.wait(lock, [&] { return done; });
    CHECK(summary.matches == 4);
    CHECK(results.size() == 3);
    for (const auto& r : results) {
        const std::string name = r.path.filename().string();
        CHECK((name == "a.cpp" || name == "b.h" || name == "c.txt"));
    }
}

TEST_CASE("a pattern full of wildcards can't take forever")
{
    const std::string pattern = "*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b";
    const std::string text(2000, 'a');
    CHECK_FALSE(cm::gitGlobMatch(pattern, text));
    CHECK_FALSE(cm::gitGlobMatch("**/**/**/**/**/**/**/x", std::string(1000, 'a') + "/y"));
}
