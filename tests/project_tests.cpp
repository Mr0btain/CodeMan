#include "TempDir.hpp"

#include "project/FileTree.hpp"
#include "project/Session.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;

namespace {

std::vector<std::string> rowNames(cm::FileTree& tree)
{
    std::vector<std::string> names;
    for (const auto* node : tree.rows())
        names.push_back(std::string(std::size_t(node->depth) * 2, ' ') + node->name);
    return names;
}

} // namespace

TEST_CASE("globs and excludes")
{
    CHECK(cm::globMatch("*.o", "main.o"));
    CHECK_FALSE(cm::globMatch("*.o", "main.cpp"));
    CHECK(cm::globMatch("cmake-build-*", "cmake-build-debug"));
    CHECK(cm::globMatch("a?c", "abc"));
    cm::Excludes excludes({".git", "build", "*.o"});
    CHECK(excludes.matches(".git"));
    CHECK(excludes.matches("x.o"));
    CHECK_FALSE(excludes.matches("builder"));
}

TEST_CASE("the tree lists folders first, loads lazily and keeps open folders on refresh")
{
    TempDir dir;
    dir.write("b.txt");
    dir.write("A.txt");
    dir.write("src/main.cpp");
    dir.write("src/util/strings.cpp");
    dir.write("build/out.o");
    dir.write(".git/HEAD");

    cm::FileTree tree(dir.path, cm::Excludes({".git", "build"}));
    const std::string root = dir.path.filename().string();
    CHECK(rowNames(tree) == std::vector<std::string>{root, "  src", "  A.txt", "  b.txt"});

    cm::FileTree::Node* src = tree.find(dir.path / "src");
    REQUIRE(src);
    CHECK_FALSE(src->loaded);
    tree.setExpanded(*src, true);
    CHECK(rowNames(tree) == std::vector<std::string>{root, "  src", "    util", "    main.cpp", "  A.txt", "  b.txt"});

    tree.setExpanded(*tree.find(dir.path / "src" / "util"), true);
    dir.write("src/new.cpp");
    dir.write("src/util/more.cpp");
    tree.refresh(dir.path / "src");
    CHECK(rowNames(tree) == std::vector<std::string>{root, "  src", "    util", "      more.cpp", "      strings.cpp",
                                                     "    main.cpp", "    new.cpp", "  A.txt", "  b.txt"});
    CHECK(tree.expandedPaths().size() == 2);
}

TEST_CASE("reveal opens the folders down to a file")
{
    TempDir dir;
    dir.write("a/b/c/deep.txt");
    cm::FileTree tree(dir.path);
    cm::FileTree::Node* node = tree.reveal(dir.path / "a/b/c/deep.txt");
    REQUIRE(node);
    CHECK(node->name == "deep.txt");
    CHECK(tree.rows().size() == 5);
    CHECK_FALSE(tree.reveal(dir.path.parent_path() / "elsewhere.txt"));

    cm::FileTree again(dir.path);
    again.expandPaths({"a", "a/b"});
    CHECK(again.rows().size() == 4);
}

TEST_CASE("the file index skips excluded folders and ranks by fuzzy score")
{
    TempDir dir;
    dir.write("src/main.cpp");
    dir.write("src/window/MainWindow.cpp");
    dir.write("tests/main_tests.cpp");
    dir.write("build/main.o");
    cm::FileIndex index;
    index.setFiles(cm::FileIndex::scan(dir.path, cm::Excludes({"build"})));
    CHECK(index.files().size() == 3);
    const auto results = index.search("main");
    REQUIRE(results.size() == 3);
    CHECK(results[0].path == "src/main.cpp");
    CHECK(index.search("mw").front().path == "src/window/MainWindow.cpp");
    CHECK(index.search("zzz").empty());
}

TEST_CASE("sessions and recent projects round trip")
{
    TempDir dir;
    cm::Session session;
    session.files = {{"src/main.cpp", 120, 40.f, 0}, {"README.md", 0, 0.f, 1}};
    session.groups = 2;
    session.active = {"src/main.cpp", "README.md"};
    session.activeGroup = 1;
    session.expandedFolders = {"src"};
    session.projectWidth = 300;
    const auto file = cm::sessionFileFor(dir.path, dir.path / "my-project");
    CHECK(file.parent_path().filename().string().rfind("my-project-", 0) == 0);
    REQUIRE(cm::saveSession(file, session));
    const cm::Session loaded = cm::loadSession(file);
    CHECK(loaded.files.size() == 2);
    CHECK(loaded.files[0].caret == 120);
    CHECK(loaded.groups == 2);
    CHECK(loaded.active[1] == "README.md");
    CHECK(loaded.activeGroup == 1);
    CHECK(loaded.projectWidth == 300);
    CHECK(cm::loadSession(dir.path / "missing.json").files.empty());
    CHECK(loaded.toolWindows.is_null()); // none saved: the workbench falls back to projectWidth and projectVisible

    // The tool-window layout is kept as it was given
    session.toolWindows = {{"windows", {{"find", {{"dock", "right"}, {"order", 0}, {"bar", true}}}}},
                           {"docks", {{"left", {{"active", "project"}, {"visible", true}, {"size", 333}}}}}};
    REQUIRE(cm::saveSession(file, session));
    const cm::Session withLayout = cm::loadSession(file);
    CHECK(withLayout.toolWindows == session.toolWindows);

    cm::RecentProjects recent(dir.path / "recent.json");
    recent.opened(dir.path / "one");
    recent.opened(dir.path / "two");
    recent.opened(dir.path / "one");
    cm::RecentProjects reread(dir.path / "recent.json");
    REQUIRE(reread.all().size() == 2);
    CHECK(reread.all()[0].name == "one");
}
