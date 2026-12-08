#include "TempDir.hpp"
#include "core/TextBuffer.hpp"
#include "ext/Packs.hpp"
#include "ui/TextLayout.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string kindAt(const cm::Syntax& syntax, const cm::TextBuffer& buffer, std::size_t offset)
{
    std::string found;
    for (const cm::HighlightSpan& span : syntax.highlights(buffer, 0, buffer.length()))
        if (span.start <= offset && offset < span.end)
            found = syntax.kinds()[span.kind];
    return found;
}

} // namespace

TEST_CASE("the built-in packs give C++ and CMake with every query compiling")
{
    const cm::PackRegistry& packs = cm::packRegistry();
    CHECK(packs.errors().empty());
    const cm::LanguageDef* cpp = packs.forFile("src/main.cpp");
    REQUIRE(cpp);
    CHECK(cpp->id == "cpp");
    CHECK(cpp->name == "C++");
    CHECK(cpp->config.lineComment == "//");
    CHECK(cpp->config.blockCommentEnd == "*/");
    CHECK(packs.forFile("include/Thing.HPP") == cpp); // extensions match in any case
    const cm::LanguageDef* cmake = packs.forFile("CMakeLists.txt");
    REQUIRE(cmake);
    CHECK(cmake->name == "CMake");
    CHECK(cmake->config.lineComment == "#");
    CHECK(packs.forFile("cmake/Deps.cmake") == cmake);
    CHECK(packs.forFile("notes.txt") == nullptr);

    for (const cm::LanguageDef* def : {cpp, cmake}) {
        auto syntax = cm::Syntax::create(def->spec);
        REQUIRE(syntax);
        CHECK(syntax->hasFolds());
        CHECK(syntax->hasOutline());
    }
}

TEST_CASE("C++ folds hide what's between a block's first and last lines")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    cm::TextBuffer buffer("namespace app {\n"      // 0
                          "int main()\n"           // 1
                          "{\n"                    // 2
                          "    if (x) {\n"         // 3
                          "        go();\n"        // 4
                          "    }\n"                // 5
                          "    return 0;\n"        // 6
                          "}\n"                    // 7
                          "}\n");                  // 8
    syntax->parse(buffer);
    const auto folds = syntax->folds();
    // The namespace's declaration_list (0-8) and the function body (2-7); the if's block has nothing to hide
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{0, 8}) != folds.end());
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{2, 7}) != folds.end());
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{3, 5}) != folds.end());
    for (const cm::FoldRange& f : folds)
        CHECK(f.endLine >= f.startLine + 2);
}

TEST_CASE("the C++ outline lists namespaces, classes, functions and fields, nested")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    cm::TextBuffer buffer("#define LIMIT 10\n"
                          "namespace app {\n"
                          "class Widget {\n"
                          "public:\n"
                          "    void draw();\n"
                          "    int width = 0;\n"
                          "};\n"
                          "void Widget::draw() { }\n"
                          "}\n"
                          "int main() { return 0; }\n");
    syntax->parse(buffer);
    const auto items = syntax->outline(buffer);
    std::vector<std::string> seen;
    for (const cm::OutlineItem& item : items)
        seen.push_back(item.kind + ":" + item.name + "@" + std::to_string(item.depth));
    const std::vector<std::string> expected = {"macro:LIMIT@0",  "namespace:app@0",        "class:Widget@1",
                                               "function:draw@2", "field:width@2",          "function:Widget::draw@1",
                                               "function:main@0"};
    CHECK(seen == expected);
    REQUIRE(!items.empty());
    CHECK(items[1].context == "namespace");
    CHECK(buffer.text(items[2].nameStart, 6) == "Widget");
}

TEST_CASE("the CMake pack highlights commands and outlines targets")
{
    const cm::LanguageDef* cmake = cm::packRegistry().language("cmake");
    REQUIRE(cmake);
    auto syntax = cm::Syntax::create(cmake->spec);
    REQUIRE(syntax);
    cm::TextBuffer buffer("# build\n"
                          "project(demo CXX)\n"
                          "option(DEMO_TESTS \"tests\" ON)\n"
                          "add_executable(demo main.cpp)\n"
                          "function(helper name)\n"
                          "  message(STATUS ${name})\n"
                          "endfunction()\n");
    syntax->parse(buffer);
    CHECK(kindAt(*syntax, buffer, 0) == "comment");
    CHECK(kindAt(*syntax, buffer, 9).rfind("function", 0) == 0); // project
    std::vector<std::string> seen;
    for (const cm::OutlineItem& item : syntax->outline(buffer))
        seen.push_back(item.kind + ":" + item.name);
    const std::vector<std::string> expected = {"namespace:demo", "field:DEMO_TESTS", "target:demo", "function:helper"};
    CHECK(seen == expected);
    const auto folds = syntax->folds();
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{4, 6}) != folds.end());
}

TEST_CASE("packs from a folder add languages, replace built-in ones and report problems")
{
    TempDir dir;
    dir.write("ini/codeman-extension.json", R"json({
        // comments are fine
        "id": "ini", "name": "INI",
        "languages": [{ "id": "ini", "name": "INI", "extensions": ["ini", ".CFG"], "lineComment": ";" }]
    })json");
    dir.write("broken/codeman-extension.json", "{ not json");
    dir.write("bad-grammar/codeman-extension.json", R"json({
        "id": "bad", "languages": [{ "id": "bad", "extensions": [".bad"], "grammar": "builtin:nope" },
                                   { "id": "worse", "extensions": [".w"], "lineComment": 3 }]
    })json");
    dir.write("cmake-override/codeman-extension.json", R"json({
        "id": "my-cmake", "languages": [{ "id": "cmake", "name": "CMake (mine)", "filenames": ["CMakeLists.txt"] }]
    })json");

    cm::PackRegistry packs;
    packs.addBuiltin();
    const cm::LanguageDef* before = packs.language("cmake");
    packs.addFolder(dir.path);
    packs.addFolder(dir.path / "missing"); // nothing there: no error

    const cm::LanguageDef* ini = packs.forFile("setup.cfg");
    REQUIRE(ini);
    CHECK(ini->name == "INI");
    CHECK(ini->config.lineComment == ";");
    CHECK(ini->spec.language == nullptr);
    CHECK(packs.forFile("x.ini") == ini);

    const cm::LanguageDef* cmake = packs.forFile("CMakeLists.txt");
    CHECK(cmake == before); // replaced in place, so pointers held elsewhere stay good
    CHECK(cmake->name == "CMake (mine)");

    const auto& errors = packs.errors();
    auto mentions = [&](const std::string& text) {
        return std::any_of(errors.begin(), errors.end(), [&](const std::string& e) { return e.find(text) != std::string::npos; });
    };
    CHECK(mentions("isn't valid JSON"));
    CHECK(mentions("builtin:nope"));
    CHECK(mentions("manifest entry"));
    CHECK(packs.language("bad") != nullptr); // loads, without a grammar
    CHECK(packs.language("worse") == nullptr);
}

TEST_CASE("a pack's \"main\" names its code extension, a .wasm in its own folder")
{
    TempDir dir;
    dir.write("tool/codeman-extension.json", R"({ "id": "tool", "name": "Tool", "main": "bin/tool.wasm" })");
    dir.write("up/codeman-extension.json", R"({ "id": "up", "main": "../elsewhere.wasm" })");
    dir.write("abs/codeman-extension.json", R"({ "id": "abs", "main": "/tmp/x.wasm" })");
    dir.write("so/codeman-extension.json", R"({ "id": "so", "main": "lib.so" })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    auto pack = [&](const std::string& id) -> const cm::PackInfo* {
        for (const cm::PackInfo& p : packs.packs())
            if (p.id == id)
                return &p;
        return nullptr;
    };
    REQUIRE(pack("tool"));
    CHECK(pack("tool")->main == "bin/tool.wasm");
    CHECK(pack("tool")->folder == dir.path / "tool");
    // The others load, without code, and say why
    for (const char* id : {"up", "abs", "so"}) {
        REQUIRE(pack(id));
        CHECK(pack(id)->main.empty());
    }
    CHECK(packs.errors().size() == 3);
    // Built-in packs have no folder to run code from
    cm::PackRegistry builtin;
    builtin.addPack(R"({ "id": "b", "main": "b.wasm" })", [](const std::string&) { return std::nullopt; }, "built in");
    CHECK(builtin.packs().at(0).main.empty());
    CHECK(builtin.errors().size() == 1);
}

TEST_CASE("a code extension declares its commands, with keys and menus, in its manifest")
{
    TempDir dir;
    dir.write("tool/codeman-extension.json", R"({ "id": "tool", "main": "tool.wasm", "commands": [
        { "id": "tool.run", "title": "Run Tool", "key": "Ctrl+Alt+T", "menu": "tools" },
        { "id": "tool.quiet", "title": "Quiet" },
        { "id": "other.x", "title": "Not Mine" },
        { "title": "No Id" } ] })");
    dir.write("nocode/codeman-extension.json", R"({ "id": "nocode", "commands": [{ "id": "nocode.x", "title": "X" }] })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    const cm::PackInfo* tool = nullptr;
    const cm::PackInfo* nocode = nullptr;
    for (const cm::PackInfo& p : packs.packs())
        (p.id == "tool" ? tool : nocode) = &p;
    REQUIRE(tool);
    REQUIRE(tool->commands.size() == 2);
    CHECK(tool->commands[0].id == "tool.run");
    CHECK(tool->commands[0].title == "Run Tool");
    CHECK(tool->commands[0].key == "Ctrl+Alt+T");
    CHECK(tool->commands[0].menu == "tools");
    CHECK(tool->commands[1].menu.empty());
    REQUIRE(nocode);
    CHECK(nocode->commands.empty());
    // other.x, the one without an id, and commands with nothing to run them
    CHECK(packs.errors().size() == 3);
}

TEST_CASE("a code extension asks for permissions in its manifest, and only ones there are")
{
    TempDir dir;
    dir.write("tool/codeman-extension.json",
              R"({ "id": "tool", "main": "tool.wasm", "permissions": ["process", "network", "process", "root"] })");
    dir.write("nocode/codeman-extension.json", R"({ "id": "nocode", "permissions": ["files"] })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    const cm::PackInfo* tool = nullptr;
    for (const cm::PackInfo& p : packs.packs())
        if (p.id == "tool")
            tool = &p;
    REQUIRE(tool);
    CHECK(tool->permissions == std::vector<std::string>{"process", "network"});
    // "root", and permissions without code to have them
    CHECK(packs.errors().size() == 2);
}

TEST_CASE("a server added at run time serves its languages until it's removed")
{
    cm::PackRegistry packs;
    cm::LanguageServerDef first;
    first.id = "pack";
    first.languages = {"zig"};
    packs.addServer(first);
    cm::LanguageServerDef added;
    added.id = "ext.zls";
    added.languages = {"zig"};
    packs.addServer(added);
    CHECK(packs.serverFor("zig")->id == "ext.zls");
    added.command = {"again"};
    packs.addServer(added); // the same id: replaced, not added twice
    CHECK(packs.server("ext.zls")->command == std::vector<std::string>{"again"});
    CHECK(packs.removeServer("ext.zls"));
    CHECK(packs.serverFor("zig")->id == "pack");
    CHECK_FALSE(packs.removeServer("ext.zls"));
}

TEST_CASE("a code extension declares tool windows, with a kit icon or an SVG of its own")
{
    TempDir dir;
    dir.write("tool/codeman-extension.json", R"({ "id": "tool", "main": "tool.wasm", "toolWindows": [
        { "id": "tool.main", "title": "Tool", "icon": "folder", "dock": "left" },
        { "id": "tool.own", "title": "Own", "icon": "icons/own.svg" },
        { "id": "tool.out", "title": "Out", "icon": "../../etc/x.svg" },
        { "id": "tool.abs", "title": "Abs", "icon": "/etc/x.svg" },
        { "id": "tool.side", "title": "Side", "dock": "top" },
        { "id": "other.x", "title": "Not Mine" } ] })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    const cm::PackInfo* tool = nullptr;
    for (const cm::PackInfo& p : packs.packs())
        if (p.id == "tool")
            tool = &p;
    REQUIRE(tool);
    REQUIRE(tool->toolWindows.size() == 2);
    CHECK(tool->toolWindows[0].icon == "folder");
    CHECK(tool->toolWindows[0].dock == "left");
    CHECK(tool->toolWindows[1].icon == (dir.path / "tool/icons/own.svg").lexically_normal().generic_string());
    CHECK(tool->toolWindows[1].dock == "right");
    // The icon out of the pack, the absolute one, the dock, and the id
    CHECK(packs.errors().size() == 4);
}

TEST_CASE("background parses find folds, and the outline while it's wanted, on their thread")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    cm::TextBuffer buffer("struct A {\n    int x;\n    int y;\n};\nint f()\n{\n    return 1;\n}\n");
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
    syntax->setWantOutline(true);
    syntax->startBackground(
        buffer, [&](std::function<void()> task) { std::lock_guard lock(mutex); tasks.push_back(std::move(task)); }, [] {});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (syntax->parsing() && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard lock(mutex);
            run.swap(tasks);
        }
        for (auto& task : run)
            task();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(syntax->parsing());
    CHECK(syntax->folds() == std::vector<cm::FoldRange>{{0, 3}, {5, 7}});
    CHECK(syntax->outlineFound());
    std::vector<std::string> names;
    for (const cm::OutlineItem& item : syntax->lastOutline())
        names.push_back(item.name);
    CHECK(names == std::vector<std::string>{"A", "x", "y", "f"});
}

TEST_CASE("a row map skips lines with no rows, as folds hide them")
{
    cm::RowMap rows;
    rows.reset(10);
    for (std::size_t line : {3, 4, 5})
        rows.setRows(line, 0); // lines 2-6 folded: 3, 4 and 5 hidden
    rows.setRows(8, 2);        // and line 8 wraps
    CHECK(rows.totalRows() == 8);
    CHECK(rows.rowOf(2) == 2);
    CHECK(rows.rowOf(6) == 3);
    CHECK(rows.lineAt(2) == 2);
    CHECK(rows.lineAt(3) == 6); // the row after line 2's is line 6's, not a hidden line's
    CHECK(rows.lineAt(5) == 8);
    CHECK(rows.lineAt(6) == 8);
    CHECK(rows.lineAt(7) == 9);
}

TEST_CASE("packs name language servers, found on PATH or in versioned install folders")
{
    const cm::LanguageServerDef* clangd = cm::packRegistry().serverFor("cpp");
    REQUIRE(clangd);
    CHECK(clangd->id == "clangd");
    CHECK(clangd->command.front() == "clangd");
    CHECK(cm::packRegistry().forFile("x.c")->lspLanguageId("x.c") == "c");
    CHECK(cm::packRegistry().forFile("x.cpp")->lspLanguageId("x.cpp") == "cpp");

#ifdef _WIN32
    const std::string exe = ".exe";
#else
    const std::string exe;
#endif
    TempDir dir;
    dir.write("tools/llvm-9/bin/codeman-test-server" + exe, "old");
    dir.write("tools/llvm-12/bin/codeman-test-server" + exe, "new");
    const std::string pattern = (dir.path / "tools/llvm-*/bin").generic_string();
    dir.write("pack/codeman-extension.json", R"json({ "id": "srv", "languageServers": [{
        "id": "test-server", "languages": ["ini"], "command": ["codeman-test-server", "--stdio"],
        "find": ["codeman-test-server"],
        "searchPaths": { "linux": [")json" + pattern + R"json("], "macos": [")json" + pattern + R"json("],
                         "windows": [")json" + pattern + R"json("] } },
        { "id": "broken" }] })json");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    const cm::LanguageServerDef* server = packs.serverFor("ini");
    REQUIRE(server);
    CHECK(server->command == std::vector<std::string>{"codeman-test-server", "--stdio"});
    // Newest version first: llvm-12 before llvm-9
    CHECK(cm::findServerProgram(*server) == (dir.path / "tools/llvm-12/bin" / ("codeman-test-server" + exe)).string());
    // A configured path wins
    const auto old = dir.path / "tools/llvm-9/bin" / ("codeman-test-server" + exe);
    CHECK(cm::findServerProgram(*server, old.string()) == old.string());
    CHECK(packs.server("broken") == nullptr);
    CHECK_FALSE(packs.errors().empty());
}

TEST_CASE("the Java pack highlights, folds and outlines Java")
{
    const cm::LanguageDef* java = cm::packRegistry().forFile("src/main/java/demo/App.java");
    REQUIRE(java);
    CHECK(java->id == "java");
    CHECK(java->config.lineComment == "//");
    auto syntax = cm::Syntax::create(java->spec);
    REQUIRE(syntax);
    CHECK(syntax->hasFolds());
    CHECK(syntax->hasOutline());
    CHECK(syntax->hasIndents());
    const std::string text = "package demo;\n"                              // 0
                             "import java.util.List;\n"                     // 1
                             "/** An app */\n"                               // 2
                             "@Deprecated\n"                                 // 3
                             "public class App {\n"                          // 4
                             "    static final int LIMIT = 3;\n"             // 5
                             "    private String name;\n"                    // 6
                             "    App(String name) { this.name = name; }\n"  // 7
                             "    int count(List<String> items) {\n"         // 8
                             "        return items.size() + LIMIT;\n"        // 9
                             "    }\n"                                       // 10
                             "    record Pair(int a, int b) {}\n"            // 11
                             "    enum Color { RED, GREEN }\n"               // 12
                             "    interface Shape { double area(); }\n"      // 13
                             "}\n";                                          // 14
    cm::TextBuffer buffer(text);
    syntax->parse(buffer);
    auto at = [&](const std::string& what, std::size_t from = 0) { return kindAt(*syntax, buffer, text.find(what, from)); };
    CHECK(at("package") == "keyword");
    CHECK(at("/** An") == "comment");
    CHECK(at("Deprecated") == "attribute");
    CHECK(at("App {") == "type");
    CHECK(at("LIMIT") == "constant");
    CHECK(at("String name;") == "type");
    CHECK(at("name;") == "property");
    CHECK(at("count") == "function.method");
    CHECK(at("items)") == "variable.parameter");
    CHECK(at("size") == "function.method");
    CHECK(at("3;") == "number");
    CHECK(at("int LIMIT").rfind("type", 0) == 0);

    std::vector<std::string> seen;
    for (const cm::OutlineItem& item : syntax->outline(buffer))
        seen.push_back(item.kind + ":" + item.name + "@" + std::to_string(item.depth));
    const std::vector<std::string> expected = {"class:App@0",      "field:LIMIT@1",     "field:name@1",
                                               "function:App@1",   "function:count@1",  "class:Pair@1",
                                               "enum:Color@1",     "field:RED@2",       "field:GREEN@2",
                                               "interface:Shape@1", "function:area@2"};
    CHECK(seen == expected);
    const auto folds = syntax->folds();
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{4, 14}) != folds.end());
    CHECK(std::find(folds.begin(), folds.end(), cm::FoldRange{8, 10}) != folds.end());
}

TEST_CASE("the Kotlin pack highlights, folds and outlines Kotlin")
{
    const cm::LanguageDef* kotlin = cm::packRegistry().forFile("src/main/kotlin/demo/App.kt");
    REQUIRE(kotlin);
    CHECK(kotlin->id == "kotlin");
    CHECK(cm::packRegistry().forFile("build.gradle.kts") == kotlin);
    auto syntax = cm::Syntax::create(kotlin->spec);
    REQUIRE(syntax);
    CHECK(syntax->hasFolds());
    CHECK(syntax->hasOutline());
    CHECK(syntax->hasIndents());
    const std::string text = "package demo.app\n"                                         // 0
                             "import kotlin.math.max\n"                                   // 1
                             "/** Doc */\n"                                               // 2
                             "@Suppress(\"x\")\n"                                         // 3
                             "data class Point(val x: Int, var y: Int = 0) : Shape {\n"   // 4
                             "    override fun area(): Double = x * 2.0\n"                // 5
                             "    companion object { const val ZERO = 0 }\n"              // 6
                             "}\n"                                                        // 7
                             "interface Shape { fun area(): Double }\n"                   // 8
                             "enum class Color { RED, GREEN }\n"                          // 9
                             "object Registry { val items = mutableListOf<String>() }\n"  // 10
                             "typealias Name = String\n"                                  // 11
                             "fun main(args: Array<String>) {\n"                          // 12
                             "    val p = Point(1)\n"                                     // 13
                             "    println(\"v ${p.x} $args\")\n"                          // 14
                             "}\n";                                                       // 15
    cm::TextBuffer buffer(text);
    syntax->parse(buffer);
    auto at = [&](const std::string& what, std::size_t from = 0) { return kindAt(*syntax, buffer, text.find(what, from)); };
    CHECK(at("package") == "keyword");
    CHECK(at("/** Doc") == "comment");
    CHECK(at("Suppress") == "attribute");
    CHECK(at("Point(") == "type");
    CHECK(at("Int,") == "type.builtin");
    CHECK(at("area") == "function");
    CHECK(at("RED") == "constant");
    CHECK(at("\"v ") == "string");
    CHECK(at("2.0") == "float");
    CHECK(at("args:") == "parameter");

    std::vector<std::string> seen;
    for (const cm::OutlineItem& item : syntax->outline(buffer))
        seen.push_back(item.kind + ":" + item.name + "@" + std::to_string(item.depth));
    const std::vector<std::string> expected = {"class:Point@0",     "field:x@1",       "field:y@1",          "function:area@1",
                                               "class:companion@1", "field:ZERO@2",    "interface:Shape@0",  "function:area@1",
                                               "class:Color@0",     "field:RED@1",     "field:GREEN@1",      "class:Registry@0",
                                               "field:items@1",     "type:Name@0",     "function:main@0"};
    CHECK(seen == expected);
    const auto folds = syntax->folds();
    CHECK(std::find_if(folds.begin(), folds.end(), [](const cm::FoldRange& f) { return f.startLine == 4 && f.endLine == 7; }) != folds.end());
}
