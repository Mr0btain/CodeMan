#pragma once

// Semantic tokens and inlay hints, as data: decoding what servers send, and naming token types the way tree-sitter's
// highlight captures are named, so the editor colors both with one set of rules.

#include "lsp/LspClient.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace cm {

/** The server's names for token types and modifiers (semanticTokensProvider.legend) */
struct SemanticLegend {
    std::vector<std::string> types;
    std::vector<std::string> modifiers;
};
SemanticLegend parseLegend(const nlohmann::json& provider);

/** One token, positions decoded from the relative format; characters count in the server's encoding */
struct SemanticToken {
    int line = 0;
    int character = 0;
    int length = 0;
    int type = 0;
    std::uint32_t modifiers = 0;
};
/** A semanticTokens/full answer's "data". Malformed data (not a multiple of 5, negative numbers) gives none */
std::vector<SemanticToken> decodeSemanticTokens(const nlohmann::json& result);

/**
 * A highlight capture name for a token type ("function.method", "variable.parameter", ...), or "" to keep
 * tree-sitter's color (operators, brackets, and types CodeMan doesn't know)
 */
std::string captureForToken(const std::string& type, std::uint32_t modifiers, const SemanticLegend& legend);

struct LspInlayHint {
    LspPosition position;
    std::string label;
    /** 1 a type, 2 a parameter name, 0 unknown */
    int kind = 0;
    bool paddingLeft = false;
    bool paddingRight = false;
};
/** An inlayHint answer; label parts are joined, hints that can't be read are left out */
std::vector<LspInlayHint> parseInlayHints(const nlohmann::json& result);

} // namespace cm
