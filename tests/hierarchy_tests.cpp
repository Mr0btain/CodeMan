#include "lsp/Hierarchy.hpp"

#include <doctest/doctest.h>

using Json = nlohmann::json;

namespace {

const char* const item = R"json({ "name": "area", "kind": 12, "detail": "int area(const Point &)", "uri": "file:///p/a.cpp",
    "range": { "start": { "line": 1, "character": 0 }, "end": { "line": 4, "character": 1 } },
    "selectionRange": { "start": { "line": 1, "character": 4 }, "end": { "line": 1, "character": 8 } },
    "data": "opaque" })json";

} // namespace

TEST_CASE("hierarchy items keep what to send back")
{
    const auto parsed = cm::parseHierarchyItem(Json::parse(item));
    REQUIRE(parsed);
    CHECK(parsed->name == "area");
    CHECK(parsed->kind == 12);
    CHECK(parsed->selectionRange.start == cm::LspPosition{1, 4});
    CHECK(parsed->raw["data"] == "opaque");
    CHECK(parsed->same(*parsed));
    CHECK(std::string(cm::symbolKindLetter(parsed->kind)) == "f");

    // Missing a name, a URI or the ranges: left out
    Json noName = Json::parse(item);
    noName.erase("name");
    Json noRange = Json::parse(item);
    noRange["selectionRange"] = 3;
    const auto items = cm::parseHierarchyItems(Json::array({Json::parse(item), noName, noRange, 7, nullptr}));
    CHECK(items.size() == 1);
    CHECK(cm::parseHierarchyItems(Json("x")).empty());
}

TEST_CASE("incoming and outgoing calls carry their call sites")
{
    const Json range = {{"start", {{"line", 8}, {"character", 12}}}, {"end", {{"line", 8}, {"character", 16}}}};
    const Json incoming = Json::array({{{"from", Json::parse(item)}, {"fromRanges", {range, range}}},
                                       {{"from", "broken"}, {"fromRanges", {range}}},
                                       {{"to", Json::parse(item)}, {"fromRanges", {range}}}});
    const auto callers = cm::parseHierarchyCalls(incoming, true);
    REQUIRE(callers.size() == 1);
    CHECK(callers[0].ranges.size() == 2);
    CHECK(callers[0].ranges[0].start == cm::LspPosition{8, 12});
    const auto callees = cm::parseHierarchyCalls(incoming, false);
    REQUIRE(callees.size() == 1);
    CHECK(callees[0].item.name == "area");
    CHECK(cm::parseHierarchyCalls(Json::object(), true).empty());
}
