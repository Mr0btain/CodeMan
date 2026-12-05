#pragma once

// Call and type hierarchies, as data: the items servers send for textDocument/prepareCallHierarchy and
// prepareTypeHierarchy, and the answers to callHierarchy/incomingCalls, outgoingCalls, typeHierarchy/supertypes and
// subtypes.

#include "lsp/LspClient.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace cm {

/** A CallHierarchyItem or TypeHierarchyItem: the two have the same fields */
struct HierarchyItem {
    std::string name;
    /** An LSP SymbolKind: 5 class, 6 method, 12 function, 23 struct, ... */
    int kind = 0;
    std::string detail;
    std::string uri;
    /** The whole symbol, and its name inside it */
    LspRange range;
    LspRange selectionRange;
    /** The item as the server sent it, to send back when asking for its callers, callees or types */
    nlohmann::json raw;

    /** Same symbol: for noticing recursion */
    bool same(const HierarchyItem& other) const
    {
        return uri == other.uri && selectionRange == other.selectionRange && name == other.name;
    }
};

/** One item; nothing if it lacks a name, a URI or its ranges */
std::optional<HierarchyItem> parseHierarchyItem(const nlohmann::json& item);
/** An array of items (prepare..., supertypes, subtypes); the ones that can't be read are left out */
std::vector<HierarchyItem> parseHierarchyItems(const nlohmann::json& result);

/** A caller (incomingCalls) or a callee (outgoingCalls), and where the calls are */
struct HierarchyCall {
    HierarchyItem item;
    /**
     * The calls' places. For callers they're in the caller's file; for callees, in the file of the item asked about
     */
    std::vector<LspRange> ranges;
};
/** incomingCalls (each entry's "from") or outgoingCalls ("to") */
std::vector<HierarchyCall> parseHierarchyCalls(const nlohmann::json& result, bool incoming);

/** A letter for a SymbolKind, as the Structure window shows kinds: "C", "f", "S", ... */
const char* symbolKindLetter(int kind);

} // namespace cm
