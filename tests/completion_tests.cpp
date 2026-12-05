#include "lsp/Completion.hpp"

#include <doctest/doctest.h>

using Json = nlohmann::json;

TEST_CASE("snippets expand with their tab stops")
{
    auto s = cm::expandSnippet("area(${1:const Point &p}, $2)$0");
    CHECK(s.text == "area(const Point &p, )");
    REQUIRE(s.stops.size() == 3);
    CHECK(s.stops[0] == std::pair<std::size_t, std::size_t>{5, 19}); // the placeholder's text, selected
    CHECK(s.stops[1] == std::pair<std::size_t, std::size_t>{21, 21});
    CHECK(s.stops[2] == std::pair<std::size_t, std::size_t>{22, 22}); // $0

    s = cm::expandSnippet("for (${1:int} ${2:i} = 0; ${2:j} < ${3:n}; ++$2) {\n\t$0\n}");
    CHECK(s.text == "for (int i = 0; j < n; ++) {\n\t\n}");
    CHECK(s.stops.size() == 4); // $2's first place counts

    s = cm::expandSnippet("${1|public,private|}: \\$x \\} ${TM_FILENAME:file} $UNKNOWN ${2:outer ${3:inner}}");
    CHECK(s.text == "public: $x } file  outer inner");
    REQUIRE(s.stops.size() == 4);
    CHECK(s.text.substr(s.stops[1].first, s.stops[1].second - s.stops[1].first) == "outer inner");
    CHECK(s.text.substr(s.stops[2].first, s.stops[2].second - s.stops[2].first) == "inner");
    CHECK(s.stops.back().first == s.text.size()); // no $0: the end

    // Broken snippets don't run past the end
    CHECK_NOTHROW(cm::expandSnippet("${1:open"));
    CHECK_NOTHROW(cm::expandSnippet("${"));
    CHECK_NOTHROW(cm::expandSnippet("$"));
    CHECK_NOTHROW(cm::expandSnippet("${1|a,b"));
}

TEST_CASE("completion lists parse, filter and sort")
{
    const Json result = Json::parse(R"json({ "isIncomplete": true, "items": [
        { "label": " area", "kind": 3, "sortText": "2", "detail": "int", "insertTextFormat": 2,
          "textEdit": { "newText": "area(${1:p})", "range": { "start": { "line": 3, "character": 4 }, "end": { "line": 3, "character": 6 } } },
          "additionalTextEdits": [{ "newText": "#include <x>\n", "range": { "start": { "line": 0, "character": 0 }, "end": { "line": 0, "character": 0 } } }] },
        { "label": "argc", "kind": 6, "sortText": "1" },
        { "label": "Arena", "kind": 7, "sortText": "0", "tags": [1] },
        { "label": "zebra", "sortText": "3" },
        { "label": 42 },
        { "label": "assert", "filterText": "assert", "insertText": "assert()" }
    ] })json");
    const cm::CompletionList list = cm::parseCompletionList(result);
    CHECK(list.incomplete);
    REQUIRE(list.items.size() == 5);
    CHECK(list.items[0].label == "area"); // clangd's leading space trimmed
    CHECK(list.items[0].snippet);
    CHECK(list.items[0].text() == "area(${1:p})");
    REQUIRE(list.items[0].textEdit);
    CHECK(list.items[0].textEdit->range.start == cm::LspPosition{3, 4});
    CHECK(list.items[0].additionalTextEdits.size() == 1);
    CHECK(list.items[2].deprecated);
    CHECK(list.items[4].text() == "assert()");

    // Nothing typed: the server's order
    auto all = cm::filterCompletions(list.items, "");
    REQUIRE(all.size() == 5);
    // "ar": exact prefixes first; the deprecated one sinks below the others; zebra doesn't match
    auto ar = cm::filterCompletions(list.items, "ar");
    std::vector<std::string> names;
    for (const auto& m : ar)
        names.push_back(list.items[m.index].label);
    CHECK(names == std::vector<std::string>{"argc", "area", "assert", "Arena"});
    CHECK(ar[0].positions == std::vector<int>{0, 1});

    CHECK(cm::parseCompletionList(Json()).items.empty());
    CHECK(cm::parseCompletionList(Json::array({{{"label", "x"}}})).items.size() == 1);

    cm::CompletionItem item = list.items[1];
    cm::mergeResolved(item, {{"label", "argc"}, {"documentation", {{"kind", "markdown"}, {"value", "count"}}}});
    CHECK(item.documentation == "count");
}

TEST_CASE("signature help finds each parameter in the label")
{
    const Json result = {{"activeSignature", 0},
                         {"activeParameter", 1},
                         {"signatures", Json::array({{{"label", "int add(int a, int b)"},
                                                      {"documentation", "Adds"},
                                                      {"parameters", Json::array({{{"label", "int a"}}, {{"label", Json::array({15, 20})}}})}}})}};
    const auto help = cm::parseSignatureHelp(result);
    REQUIRE(help);
    CHECK(help->activeParameter == 1);
    const auto& s = help->signatures[0];
    CHECK(s.documentation == "Adds");
    REQUIRE(s.parameters.size() == 2);
    CHECK(s.label.substr(s.parameters[0].first, s.parameters[0].second - s.parameters[0].first) == "int a");
    CHECK(s.label.substr(s.parameters[1].first, s.parameters[1].second - s.parameters[1].first) == "int b");
    CHECK_FALSE(cm::parseSignatureHelp(Json()));
    CHECK_FALSE(cm::parseSignatureHelp({{"signatures", Json::array()}}));
    CHECK_FALSE(cm::parseSignatureHelp({{"signatures", Json::array({{{"label", 3}}})}}));
}
