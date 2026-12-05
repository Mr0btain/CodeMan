#include "TempDir.hpp"

#include "core/Commands.hpp"
#include "core/FileWatcher.hpp"
#include "core/Settings.hpp"
#include "core/TextFile.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

TEST_CASE("JSON with comments and trailing commas")
{
    const auto json = cm::parseJsonc(R"({
        // a comment
        "a": 1, /* another */
        "url": "http://example.com/*not a comment*/",
        "list": [1, 2,],
    })");
    REQUIRE(json.is_object());
    CHECK(json["a"] == 1);
    CHECK(json["url"] == "http://example.com/*not a comment*/");
    CHECK(json["list"].size() == 2);

    std::string error;
    CHECK(cm::parseJsonc("{ \"a\": }", &error).is_null());
    CHECK_FALSE(error.empty());
}

TEST_CASE("settings: defaults, then user, then project")
{
    TempDir dir;
    cm::Settings settings;
    CHECK(settings.get("editor.tabSize", 0) == 4);
    CHECK(settings.get("theme.palette", std::string()) == "bench");

    dir.write("user.json", R"({ "editor": { "tabSize": 2 }, "theme.palette": "copper" })");
    settings.loadUser(dir.path / "user.json");
    CHECK(settings.get("editor.tabSize", 0) == 2);
    CHECK(settings.get("theme.palette", std::string()) == "copper"); // flat key with a dot
    CHECK(settings.get("editor.insertSpaces", false) == true);       // still from the defaults

    dir.write("project.json", R"({ "editor": { "tabSize": 8 } })");
    settings.loadProject(dir.path / "project.json");
    CHECK(settings.get("editor.tabSize", 0) == 8);

    int changes = 0;
    settings.onChange([&] { ++changes; });
    REQUIRE(settings.set("editor.insertSpaces", false));
    CHECK(changes == 1);
    CHECK(settings.get("editor.insertSpaces", true) == false);
    const auto saved = cm::parseJsonc(readAll(dir.path / "user.json"));
    CHECK(saved["editor"]["insertSpaces"] == false);
    CHECK(saved["editor"]["tabSize"] == 2);

    // A wrong type falls back
    CHECK(settings.get("editor.tabSize", std::string("x")) == "x");
}

TEST_CASE("a broken settings file reports an error and counts as empty")
{
    TempDir dir;
    dir.write("user.json", "{ \"editor\": ");
    cm::Settings settings;
    settings.loadUser(dir.path / "user.json");
    CHECK_FALSE(settings.error().empty());
    CHECK(settings.get("editor.tabSize", 0) == 4);
}

TEST_CASE("commands run when enabled")
{
    cm::CommandRegistry commands;
    int runs = 0;
    bool enabled = false;
    commands.add({.id = "test.go", .title = "Go", .run = [&] { ++runs; }, .enabled = [&] { return enabled; }});
    CHECK_FALSE(commands.run("test.go"));
    enabled = true;
    CHECK(commands.run("test.go"));
    CHECK(runs == 1);
    CHECK_FALSE(commands.run("test.missing"));
    commands.add({.id = "test.go", .title = "Go again", .run = [&] { runs += 10; }});
    CHECK(commands.all().size() == 1);
    commands.run("test.go");
    CHECK(runs == 11);
}

TEST_CASE("fuzzy matching prefers word starts, file names and short texts")
{
    CHECK(cm::fuzzyMatch("spr", "Split Right").matched);
    CHECK_FALSE(cm::fuzzyMatch("xyz", "Split Right").matched);
    CHECK(cm::fuzzyMatch("", "anything").matched);

    // Word starts beat letters in the middle
    CHECK(cm::fuzzyMatch("sr", "Split Right").score > cm::fuzzyMatch("sr", "Sort order").score);
    // The file name beats a folder with the same letters
    CHECK(cm::fuzzyMatch("main", "src/main.cpp").score > cm::fuzzyMatch("main", "main/other.cpp").score);
    // Shorter wins a tie
    CHECK(cm::fuzzyMatch("main", "main.cpp").score > cm::fuzzyMatch("main", "main_window.cpp").score);
    // camelCase humps
    CHECK(cm::fuzzyMatch("fw", "src/core/FileWatcher.cpp").matched);
    CHECK(cm::fuzzyMatch("fw", "src/core/FileWatcher.cpp").score > cm::fuzzyMatch("fw", "src/core/firmware.cpp").score);

    const auto match = cm::fuzzyMatch("mc", "src/main.cpp");
    REQUIRE(match.positions.size() == 2);
    CHECK(match.positions[0] == 4);  // m of main
    CHECK(match.positions[1] == 9);  // c of cpp
}

TEST_CASE("text files keep their byte order mark and line ends")
{
    TempDir dir;
    const auto crlf = dir.write("crlf.txt", "\xEF\xBB\xBFone\r\ntwo\r\n");
    cm::TextFile file = cm::readTextFile(crlf);
    REQUIRE(file.ok);
    CHECK(file.bom);
    CHECK(file.crlf);
    CHECK(file.text == "one\r\ntwo\r\n");
    REQUIRE(cm::writeTextFile(crlf, file.text + "three\r\n", file.bom));
    CHECK(readAll(crlf) == "\xEF\xBB\xBFone\r\ntwo\r\nthree\r\n");

    const auto binary = dir.write("data.bin", std::string("ab\0cd", 5));
    CHECK(cm::readTextFile(binary).binary);
    CHECK_FALSE(cm::readTextFile(dir.path / "missing.txt").ok);
    CHECK_FALSE(cm::readTextFile(crlf, 4).ok); // over the size limit
}

TEST_CASE("encodings: UTF-16 with and without a byte order mark, Windows-1252, and round trips")
{
    TempDir dir;
    const auto le = dir.write("le.txt", std::string("\xFF\xFEh\0i\0\n\0\xE9\0", 10));
    cm::TextFile a = cm::readTextFile(le);
    REQUIRE(a.ok);
    CHECK(a.encoding == cm::Encoding::Utf16LE);
    CHECK(a.bom);
    CHECK(a.text == "hi\n\xC3\xA9");
    REQUIRE(cm::writeTextFile(le, a.text + "!", a.bom, a.encoding));
    CHECK(readAll(le) == std::string("\xFF\xFEh\0i\0\n\0\xE9\0!\0", 12));

    const auto be = dir.write("be.txt", std::string("\0a\0b\0c\0d", 8));
    cm::TextFile b = cm::readTextFile(be);
    CHECK(b.encoding == cm::Encoding::Utf16BE);
    CHECK(b.text == "abcd");
    CHECK_FALSE(b.binary);

    const auto old = dir.write("old.txt", "caf\xE9 \x93quoted\x94 \x81");
    cm::TextFile c = cm::readTextFile(old);
    CHECK(c.encoding == cm::Encoding::Windows1252);
    CHECK(c.text == "caf\xC3\xA9 \xE2\x80\x9Cquoted\xE2\x80\x9D \xC2\x81");
    REQUIRE(cm::writeTextFile(old, c.text, false, c.encoding));
    CHECK(readAll(old) == "caf\xE9 \x93quoted\x94 \x81");

    std::string error;
    CHECK_FALSE(cm::writeTextFile(old, "\xE2\x82\xAC \xE6\x97\xA5", false, cm::Encoding::Latin1, &error));
    CHECK(!error.empty());
    CHECK(cm::isValidUtf8("\xE6\x97\xA5"));
    CHECK_FALSE(cm::isValidUtf8("\xE6\x97"));
    CHECK_FALSE(cm::isValidUtf8("\xC0\x80")); // overlong
    CHECK(cm::readTextFile(le, 1 << 20, cm::Encoding::Latin1).encoding == cm::Encoding::Latin1);
}

TEST_CASE("the file watcher reports changed folders")
{
    TempDir dir;
    dir.write("src/a.cpp");
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
    std::set<fs::path> seen;
    auto watcher = cm::FileWatcher::start(
        dir.path, [&](std::function<void()> task) { std::lock_guard lock(mutex); tasks.push_back(std::move(task)); },
        [&](const std::set<fs::path>& folders) { seen.insert(folders.begin(), folders.end()); });
    REQUIRE(watcher);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    dir.write("src/b.cpp", "new");

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    const fs::path src = (dir.path / "src").lexically_normal();
    while (!seen.count(src) && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard lock(mutex);
            run.swap(tasks);
        }
        for (auto& task : run)
            task();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(seen.count(src) == 1);
}

TEST_CASE("what to run comes from the user's settings, never a project's")
{
    TempDir dir;
    cm::Settings settings;
    dir.write("user.json", R"({ "lsp": { "clangd": { "path": "/usr/bin/clangd" } } })");
    settings.loadUser(dir.path / "user.json");
    // A cloned project trying to pick the program and its arguments
    dir.write("project.json", R"({ "lsp": { "clangd": { "path": "./evil", "args": ["--query-driver=**"] } } })");
    settings.loadProject(dir.path / "project.json");
    CHECK(settings.get("lsp.clangd.path", std::string()) == "./evil"); // ordinary lookups see the project's
    CHECK(settings.getFromUser("lsp.clangd.path", std::string()) == "/usr/bin/clangd");
    CHECK(settings.getFromUser("lsp.clangd.args", std::vector<std::string>{"x"}).empty()); // the default, []
}
