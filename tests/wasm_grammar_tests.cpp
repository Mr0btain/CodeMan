// Grammars built to WebAssembly: the SDK's Zig pack, and what's refused

#include "TempDir.hpp"
#include "core/TextBuffer.hpp"
#include "ext/Packs.hpp"
#include "syntax/WasmGrammars.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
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

bool mentions(const std::vector<std::string>& errors, const std::string& text)
{
    return std::any_of(errors.begin(), errors.end(), [&](const std::string& e) { return e.find(text) != std::string::npos; });
}

} // namespace

TEST_CASE("the SDK's Zig pack highlights, folds and outlines Zig with its Wasm grammar")
{
    if (!cm::wasmGrammarsSupported())
        return;
    cm::PackRegistry packs;
    packs.addFolder(CM_SDK_SAMPLES);
    CHECK(packs.errors().empty());
    const cm::LanguageDef* zig = packs.forFile("src/main.zig");
    REQUIRE(zig);
    CHECK(packs.forFile("build.zig.zon") == zig);
    REQUIRE(zig->spec.language);

    auto syntax = cm::Syntax::create(zig->spec);
    REQUIRE(syntax);
    CHECK(syntax->hasFolds());
    CHECK(syntax->hasOutline());
    CHECK(syntax->hasIndents());
    const std::string text = "const std = @import(\"std\");\n"            // 0
                             "/// A point\n"                               // 1
                             "const Point = struct {\n"                    // 2
                             "    x: i32,\n"                               // 3
                             "    y: i32 = 0,\n"                           // 4
                             "    pub fn len(self: Point) i32 {\n"         // 5
                             "        return self.x + self.y;\n"           // 6
                             "    }\n"                                     // 7
                             "};\n"                                        // 8
                             "const Color = enum { red, green };\n"        // 9
                             "pub fn main() !void {\n"                     // 10
                             "    const p = Point{ .x = 1 };\n"            // 11
                             "    std.debug.print(\"{d}\\n\", .{p.len()});\n" // 12
                             "}\n"                                         // 13
                             "test \"len\" {\n"                            // 14
                             "    try std.testing.expect(true);\n"         // 15
                             "}\n";                                        // 16
    cm::TextBuffer buffer(text);
    syntax->parse(buffer);
    auto at = [&](const std::string& what, std::size_t from = 0) { return kindAt(*syntax, buffer, text.find(what, from)); };
    CHECK(at("const") == "keyword");
    CHECK(at("@import") == "keyword.import");
    CHECK(at("/// A") == "comment");
    CHECK(at("Point =") == "type");
    CHECK(at("i32") == "type.builtin");
    CHECK(at("\"{d}") == "string");
    CHECK(at("len(") == "function");

    std::vector<std::string> seen;
    for (const cm::OutlineItem& item : syntax->outline(buffer))
        seen.push_back(item.kind + ":" + item.name + "@" + std::to_string(item.depth));
    const std::vector<std::string> expected = {"struct:Point@0", "field:x@1",    "field:y@1",      "function:len@1",
                                               "enum:Color@0",   "field:red@1",  "field:green@1",  "function:main@0",
                                               "function:\"len\"@0"};
    CHECK(seen == expected);
    const auto folds = syntax->folds();
    CHECK(std::find_if(folds.begin(), folds.end(), [](const cm::FoldRange& f) { return f.startLine == 2 && f.endLine == 8; }) != folds.end());

    // A background parse runs the grammar on another thread, in a store of its own
    auto background = cm::Syntax::create(zig->spec);
    REQUIRE(background);
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
    background->setWantOutline(true);
    background->startBackground(
        buffer, [&](std::function<void()> task) { std::lock_guard lock(mutex); tasks.push_back(std::move(task)); }, [] {});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (background->parsing() && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard lock(mutex);
            run.swap(tasks);
        }
        for (auto& task : run)
            task();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(background->parsing());
    CHECK(background->outlineFound());
    CHECK(background->lastOutline().size() == expected.size());
}

TEST_CASE("a Wasm grammar must be a .wasm in its pack's folder, and real WebAssembly")
{
    TempDir dir;
    dir.write("a/codeman-extension.json", R"({ "id": "a", "languages": [{ "id": "a", "extensions": [".a"],
                                               "grammar": { "wasm": "../b/grammar.wasm" } }] })");
    dir.write("b/grammar.wasm", "not WebAssembly");
    dir.write("b/codeman-extension.json", R"({ "id": "b", "languages": [{ "id": "b", "extensions": [".b"],
                                               "grammar": { "wasm": "grammar.wasm" } }] })");
    dir.write("c/codeman-extension.json", R"({ "id": "c", "languages": [{ "id": "c", "extensions": [".c1"],
                                               "grammar": { "wasm": "missing.wasm" } }] })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    const auto& errors = packs.errors();
    CHECK(mentions(errors, "must be a .wasm file in the pack's folder"));
    if (cm::wasmGrammarsSupported()) {
        CHECK(mentions(errors, "isn't valid WebAssembly"));
        CHECK(mentions(errors, "no grammar"));
    } else {
        CHECK(mentions(errors, "can't run WebAssembly grammars"));
    }
    // Each still loads, without a grammar
    for (const char* id : {"a", "b", "c"}) {
        REQUIRE(packs.language(id));
        CHECK(packs.language(id)->spec.language == nullptr);
    }
}

TEST_CASE("the SDK's templates are packs, with the SDK's own WIT")
{
    const std::filesystem::path sdk = CM_SDK;
    auto read = [](const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string wit = read(sdk / "wit" / "extension.wit");
    REQUIRE_FALSE(wit.empty());
    for (const char* name : {"cpp", "rust"}) {
        CAPTURE(std::string(name));
        // A copy, so a template copied anywhere still builds; this keeps it the same as the SDK's
        CHECK(read(sdk / "templates" / name / "wit" / "extension.wit") == wit);
        cm::PackRegistry packs;
        CHECK(packs.addPack(read(sdk / "templates" / name / "codeman-extension.json"),
                            [](const std::string&) { return std::nullopt; }, "template", sdk / "templates" / name));
        CHECK(packs.errors().empty());
    }
}

TEST_CASE("a folder pack's query that doesn't compile is reported with its file, line and column, and left out")
{
    if (!cm::wasmGrammarsSupported())
        return;
    TempDir dir;
    const std::filesystem::path zig = std::filesystem::path(CM_SDK_SAMPLES) / "zig";
    std::filesystem::create_directories(dir.path / "z/grammar");
    std::filesystem::copy_file(zig / "grammar/tree-sitter-zig.wasm", dir.path / "z/grammar/tree-sitter-zig.wasm");
    dir.write("z/codeman-extension.json", R"({ "id": "z", "languages": [{ "id": "z", "extensions": [".z"],
        "grammar": { "wasm": "grammar/tree-sitter-zig.wasm", "name": "zig" },
        "queries": { "highlights": ["a.scm", "b.scm"], "folds": ["folds.scm"] } }] })");
    dir.write("z/a.scm", "(comment) @comment\n");
    dir.write("z/b.scm", "(identifier) @variable\n  (nope) @x\n");
    dir.write("z/folds.scm", "(block) @fold\n");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);
    REQUIRE(packs.errors().size() == 1);
    CHECK(packs.errors()[0].find("the highlights query doesn't compile: b.scm:2:4: a node type the grammar doesn't "
                                 "have, at \"nope) @x\"") != std::string::npos);
    const cm::LanguageDef* z = packs.language("z");
    REQUIRE(z);
    CHECK(z->spec.language == nullptr); // no highlights: not worth a parse
}
