#include "core/Search.hpp"

#include <doctest/doctest.h>

using cm::Matcher;
using cm::SearchQuery;

TEST_CASE("plain search ignores case unless asked, and finds whole words")
{
    auto any = Matcher::compile({"foo"});
    REQUIRE(any);
    CHECK(any->findAll("Foo food foo.bar").size() == 3);
    auto exact = Matcher::compile({"foo", true});
    CHECK(exact->findAll("Foo food foo.bar").size() == 2);
    auto words = Matcher::compile({"foo", false, true});
    const auto found = words->findAll("Foo food foo.bar");
    REQUIRE(found.size() == 2);
    CHECK(found[1] == cm::MatchRange{9, 12});
    // Characters that mean something in a pattern are plain text here
    CHECK(Matcher::compile({"a.b(c)"})->findAll("a.b(c) axb(c)").size() == 1);
}

TEST_CASE("regular expressions: lines, groups and replacements")
{
    SearchQuery query{"^(\\w+) = (\\d+);$", true, false, true};
    auto matcher = Matcher::compile(query);
    REQUIRE(matcher);
    const std::string text = "int\r\nx = 1;\r\ny = 22;\n";
    const auto found = matcher->findAll(text);
    REQUIRE(found.size() == 2);
    CHECK(matcher->expand(text, found[1], "$2 => ${1}$$\\t") == "22 => y$\t");

    std::string error;
    CHECK_FALSE(Matcher::compile({"(unclosed", false, false, true}, &error));
    CHECK(!error.empty());
    CHECK_FALSE(Matcher::compile({""}));
    // Empty matches don't loop forever and aren't reported
    CHECK(Matcher::compile({"x*", false, false, true})->findAll("abc").empty());
    // Invalid UTF-8 in the text doesn't stop the search
    CHECK(Matcher::compile({"b"})->findAll("a\xFF" "b").size() == 1);
}
