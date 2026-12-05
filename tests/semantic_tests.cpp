#include "lsp/Semantic.hpp"

#include <doctest/doctest.h>

using Json = nlohmann::json;

TEST_CASE("semantic tokens decode from the relative format")
{
    // line 1 col 4 len 4 type 1; same line +6 len 1 type 2 mod 1; line 3 col 2 len 3 type 0
    const auto tokens = cm::decodeSemanticTokens({{"data", {1, 4, 4, 1, 0, 0, 6, 1, 2, 1, 2, 2, 3, 0, 0}}});
    REQUIRE(tokens.size() == 3);
    CHECK(tokens[0].line == 1);
    CHECK(tokens[0].character == 4);
    CHECK(tokens[1].line == 1);
    CHECK(tokens[1].character == 10);
    CHECK(tokens[1].modifiers == 1u);
    CHECK(tokens[2].line == 3);
    CHECK(tokens[2].character == 2);
    // Malformed: none
    CHECK(cm::decodeSemanticTokens({{"data", {1, 2, 3}}}).empty());
    CHECK(cm::decodeSemanticTokens({{"data", {0, -1, 2, 0, 0}}}).empty());
    CHECK(cm::decodeSemanticTokens({{"data", {0, "x", 2, 0, 0}}}).empty());
    CHECK(cm::decodeSemanticTokens(Json()).empty());
}

TEST_CASE("token types become highlight capture names")
{
    const cm::SemanticLegend legend = cm::parseLegend(Json::parse(
        R"({ "legend": { "tokenTypes": ["variable", "parameter", "method", "macro", "operator"],
                         "tokenModifiers": ["declaration", "readonly", "static"] }, "full": true })"));
    REQUIRE(legend.types.size() == 5);
    CHECK(cm::captureForToken("parameter", 0, legend) == "variable.parameter");
    CHECK(cm::captureForToken("method", 0, legend) == "function.method");
    CHECK(cm::captureForToken("class", 0, legend) == "type");
    CHECK(cm::captureForToken("enumMember", 0, legend) == "constant");
    CHECK(cm::captureForToken("variable", 0, legend) == "variable");
    CHECK(cm::captureForToken("variable", 0b110, legend) == "constant"); // static readonly
    CHECK(cm::captureForToken("operator", 0, legend).empty());
    CHECK(cm::parseLegend(Json()).types.empty());
}

TEST_CASE("inlay hints parse, with label parts joined")
{
    const auto hints = cm::parseInlayHints(Json::parse(R"json([
        { "position": { "line": 8, "character": 17 }, "label": "p:", "kind": 2, "paddingRight": true },
        { "position": { "line": 3, "character": 8 }, "label": [{ "value": ": " }, { "value": "int" }], "kind": 1 },
        { "position": { "line": 1 }, "label": "broken" },
        { "position": { "line": 1, "character": 0 }, "label": "" }
    ])json"));
    REQUIRE(hints.size() == 2);
    CHECK(hints[0].label == "p:");
    CHECK(hints[0].kind == 2);
    CHECK(hints[0].paddingRight);
    CHECK_FALSE(hints[0].paddingLeft);
    CHECK(hints[1].label == ": int");
    CHECK(hints[1].position == cm::LspPosition{3, 8});
    CHECK(cm::parseInlayHints(Json()).empty());
}
