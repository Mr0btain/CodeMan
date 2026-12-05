#include "core/TextBuffer.hpp"
#include "lsp/WorkspaceEdit.hpp"

#include <doctest/doctest.h>

using Json = nlohmann::json;

namespace {
std::string uri(const char* path) { return cm::LspClient::fileUri(path); }
} // namespace

TEST_CASE("workspace edits parse from changes and documentChanges")
{
#ifdef _WIN32
    const char* a = "C:/p/a.cpp";
    const char* b = "C:/p/b.h";
#else
    const char* a = "/p/a.cpp";
    const char* b = "/p/b.h";
#endif
    Json range = Json::parse(R"({ "start": { "line": 0, "character": 4 }, "end": { "line": 0, "character": 8 } })");
    Json changes = {{"changes", {{uri(a), Json::array({{{"range", range}, {"newText", "size"}}})},
                                 {uri(b), Json::array({{{"range", range}, {"newText", "size"}}, {{"range", 3}}})}}}};
    auto plan = cm::parseWorkspaceEdit(changes);
    REQUIRE(plan.files.size() == 2);
    CHECK(plan.unsupported.empty());
    for (const auto& f : plan.files)
        CHECK(f.edits.size() == 1); // the broken edit is left out

    Json documentChanges = {
        {"documentChanges",
         Json::array({{{"textDocument", {{"uri", uri(a)}, {"version", 3}}}, {"edits", Json::array({{{"range", range}, {"newText", "x"}}})}},
                      {{"textDocument", {{"uri", uri(a)}, {"version", 3}}}, {"edits", Json::array({{{"range", range}, {"newText", "y"}}})}},
                      {{"kind", "create"}, {"uri", uri(b)}}})},
        {"changes", Json::object()}};
    plan = cm::parseWorkspaceEdit(documentChanges);
    REQUIRE(plan.files.size() == 1);
    CHECK(plan.files[0].path == std::filesystem::path(a));
    CHECK(plan.files[0].edits.size() == 2); // merged
    CHECK(plan.unsupported == std::vector<std::string>{"create b.h"});
    CHECK(cm::parseWorkspaceEdit(Json()).files.empty());
}

TEST_CASE("LSP edits become sorted byte edits, and apply to text")
{
    const cm::TextBuffer buffer("int area(int w);\nint x = area(2);\n");
    auto edit = [](int l1, int c1, int l2, int c2, const char* text) {
        return cm::LspTextEdit{{{l1, c1}, {l2, c2}}, text};
    };
    // Out of order, two inserts at one place (kept in order), and one overlapping (dropped)
    const std::vector<cm::LspTextEdit> edits{edit(1, 8, 1, 12, "size"), edit(0, 4, 0, 8, "size"), edit(0, 0, 0, 0, "// a\n"),
                                             edit(0, 0, 0, 0, "// b\n"), edit(0, 5, 0, 9, "zzz")};
    const auto bytes = cm::toTextEdits(buffer, edits, true);
    REQUIRE(bytes.size() == 3);
    CHECK(bytes[0].text == "// a\n// b\n");
    CHECK(cm::applyTextEdits(buffer.text(), bytes) == "// a\n// b\nint size(int w);\nint x = size(2);\n");
    // Past the end clamps
    CHECK(cm::applyTextEdits("abc", cm::toTextEdits(cm::TextBuffer("abc"), {edit(5, 0, 9, 0, "!")}, true)) == "abc!");
}

TEST_CASE("code actions: quick fixes first, preferred first")
{
    const Json result = Json::parse(R"json([
        { "title": "Extract variable", "kind": "refactor.extract", "command": { "title": "x", "command": "clangd.applyTweak", "arguments": [1] } },
        { "title": "Run thing", "command": "doThing", "arguments": [] },
        { "title": "change 'ar' to 'area'", "kind": "quickfix", "edit": { "changes": {} } },
        { "title": "include <vector>", "kind": "quickfix", "isPreferred": true, "edit": { "changes": {} } },
        { "title": "Can't", "kind": "refactor", "disabled": { "reason": "no selection" } },
        { "kind": "quickfix" }
    ])json");
    const auto actions = cm::parseCodeActions(result);
    REQUIRE(actions.size() == 5);
    CHECK(actions[0].title == "include <vector>");
    CHECK(actions[1].title == "change 'ar' to 'area'");
    CHECK(actions[1].edit.is_object());
    CHECK(actions[2].title == "Extract variable");
    CHECK(actions[2].command.value("command", "") == "clangd.applyTweak");
    CHECK(actions[3].command.value("command", "") == "doThing"); // a bare Command
    CHECK(actions[4].disabled == "no selection");
    CHECK(cm::parseCodeActions(Json()).empty());
}

TEST_CASE("prepareRename answers, and names")
{
    auto range = cm::parsePrepareRename(Json::parse(R"({ "start": { "line": 1, "character": 2 }, "end": { "line": 1, "character": 6 } })"));
    REQUIRE(range);
    CHECK(range->range->start == cm::LspPosition{1, 2});
    auto placeholder = cm::parsePrepareRename(Json::parse(
        R"({ "range": { "start": { "line": 0, "character": 0 }, "end": { "line": 0, "character": 1 } }, "placeholder": "p" })"));
    REQUIRE(placeholder);
    CHECK(placeholder->placeholder == "p");
    CHECK(cm::parsePrepareRename(Json::parse(R"({ "defaultBehavior": true })")));
    CHECK_FALSE(cm::parsePrepareRename(Json()));
    CHECK(cm::isIdentifier("area_2"));
    CHECK_FALSE(cm::isIdentifier("2area"));
    CHECK_FALSE(cm::isIdentifier("a b"));
    CHECK_FALSE(cm::isIdentifier(""));
}
