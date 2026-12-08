#include "ext/PanelMarkup.hpp"

#include <doctest/doctest.h>

using cm::PanelElement;
using cm::PanelNode;
using Json = nlohmann::json;

namespace {

/** [markup] with [data], or the error */
PanelElement render(const std::string& markup, const Json& data = Json::object(), std::string* error = nullptr)
{
    PanelNode root;
    std::string why = cm::parsePanel(markup, root);
    PanelElement out;
    if (why.empty())
        why = cm::renderPanel(root, data, out);
    if (error)
        *error = why;
    else
        REQUIRE_MESSAGE(why.empty(), why);
    return out;
}

std::string parseError(const std::string& markup)
{
    PanelNode root;
    return cm::parsePanel(markup, root);
}

} // namespace

TEST_CASE("panel markup fills in text and attributes from the data")
{
    const PanelElement root = render(R"(<column gap="small">
        <text style="title">Hello, {{user.name}}!</text>
        <button variant="primary" on-click="go" value="{{user.id}}">Go &amp; see</button>
        <text>{{ missing }}{{count}} {{flag}}</text>
    </column>)",
                                     {{"user", {{"name", "Ada"}, {"id", 7}}}, {"count", 3}, {"flag", true}});
    REQUIRE(root.children.size() == 1);
    const PanelElement& column = root.children[0];
    CHECK(column.tag == "column");
    CHECK(column.attr("gap") == "small");
    REQUIRE(column.children.size() == 3);
    CHECK(column.children[0].text == "Hello, Ada!");
    CHECK(column.children[1].tag == "button");
    CHECK(column.children[1].text == "Go & see");
    CHECK(column.children[1].attr("value") == "7");
    CHECK(column.children[1].attr("on-click") == "go");
    CHECK(column.children[2].text == "3 true");
}

TEST_CASE("panel markup repeats for each item, and keeps or drops what an if says")
{
    const Json data = {{"files", {{{"name", "a.zig"}}, {{"name", "b.zig"}}}}, {"busy", false}, {"empty", Json::array()}};
    const PanelElement root = render(R"(
        <for each="file in files"><item title="{{file.name}}" value="{{index}}"/></for>
        <if test="busy"><progress/></if>
        <if not="busy"><text>idle</text></if>
        <if test="empty"><text>never</text></if>
        <if not="empty"><text>nothing</text></if>
        <for each="x in nothing"><text>never</text></for>
        <text>{{files.1.name}}</text>)",
                                     data);
    REQUIRE(root.children.size() == 5);
    CHECK(root.children[0].attr("title") == "a.zig");
    CHECK(root.children[0].attr("value") == "0");
    CHECK(root.children[1].attr("title") == "b.zig");
    CHECK(root.children[1].attr("value") == "1");
    CHECK(root.children[2].text == "idle");
    CHECK(root.children[3].text == "nothing");
    CHECK(root.children[4].text == "b.zig");

    // Loops in loops: the inner variable and index come first
    const PanelElement nested = render(R"(<for each="g in groups"><for each="n in g.names"><text>{{g.id}}:{{n}}:{{index}}</text></for></for>)",
                                       {{"groups", {{{"id", "x"}, {"names", {"p", "q"}}}, {{"id", "y"}, {"names", {"r"}}}}}});
    REQUIRE(nested.children.size() == 3);
    CHECK(nested.children[0].text == "x:p:0");
    CHECK(nested.children[1].text == "x:q:1");
    CHECK(nested.children[2].text == "y:r:0");
}

TEST_CASE("a dropdown's options come from the data")
{
    const PanelElement root = render(R"(<dropdown options="langs" value="{{lang}}"/>)",
                                     {{"langs", {"zig", {{"value", "c"}, {"label", "C"}}}}, {"lang", "c"}});
    REQUIRE(root.children.size() == 1);
    const PanelElement& dropdown = root.children[0];
    CHECK(dropdown.attr("value") == "c");
    REQUIRE(dropdown.children.size() == 2);
    CHECK(dropdown.children[0].attr("value") == "zig");
    CHECK(dropdown.children[0].text == "zig");
    CHECK(dropdown.children[1].attr("value") == "c");
    CHECK(dropdown.children[1].text == "C");
}

TEST_CASE("panel markup is only CodeMan's elements, and says where it's wrong")
{
    CHECK(parseError("<div/>") == "line 1: there's no element <div>");
    CHECK(parseError("<column>\n<img src=\"/etc/passwd\"/></column>") == "line 2: there's no element <img>");
    CHECK(parseError("<text style=\"x\" onclick=\"y\">a</text>") == "line 1: <text> has no attribute onclick");
    CHECK(parseError("<column>loose</column>") == "line 1: <column> can't hold text: put it in a <text>");
    CHECK(parseError("<text><button>x</button></text>") == "line 1: <text> holds only text");
    CHECK(parseError("<separator>x</separator>") == "line 1: <separator> can't hold text: put it in a <text>");
    CHECK(parseError("<column>") == "line 1: <column> doesn't end");
    CHECK(parseError("<column></row>") == "line 1: </row> where </column> was expected");
    CHECK(parseError("</column>") == "line 1: </column> closes nothing");
    CHECK(parseError("<text>a < b</text>") == "line 1: a < starts an element (&lt; for a <)");
    CHECK(parseError("<text>&nbsp;</text>") == "line 1: there's no entity &nbsp;");
    CHECK(parseError("<!DOCTYPE x>") == "line 1: only elements, text and comments: no <! or <?");
    CHECK(parseError("<text style=x>a</text>") == "line 1: style's value needs quotes");
    CHECK(parseError("<text style=\"a\" style=\"b\">a</text>") == "line 1: style is there twice");
    CHECK(parseError("<for each=\"files\"/>") == "line 1: <for each=\"name in path\">");
    CHECK(parseError("<if/>") == "line 1: <if> has a test=\"path\" or a not=\"path\"");
    CHECK(parseError("<!-- fine --><text>&#x41;&#66;</text>").empty());
}

TEST_CASE("panel markup has limits: size, depth and elements")
{
    cm::PanelLimits small;
    small.markupBytes = 64;
    small.depth = 3;
    small.elements = 10;
    PanelNode root;
    CHECK(cm::parsePanel(std::string(65, ' '), root, small) == "the markup is over 0 KB");
    CHECK(cm::parsePanel("<column><column><column><column/></column></column></column>", root, small) ==
          "line 1: elements are nested more than 3 deep");
    REQUIRE(cm::parsePanel("<for each=\"x in xs\"><text>{{x}}</text></for>", root, small).empty());
    PanelElement out;
    CHECK(cm::renderPanel(root, {{"xs", Json::array({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})}}, out, small) ==
          "more than 10 elements");
    CHECK(cm::renderPanel(root, {{"xs", Json::array({1, 2, 3})}}, out, small).empty());
}
