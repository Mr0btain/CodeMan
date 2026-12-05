#pragma once

// Completion and signature help, as data: parsing what servers send, LSP snippets, and filtering and ordering
// completion items as the user types. The popups that show them live in the app (src/app/Completion).

#include "lsp/LspClient.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cm {

struct CompletionItem {
    std::string label;
    /** The type or signature, shown faint beside the label */
    std::string detail;
    /** CompletionItemKind: 2 method, 3 function, 4 constructor, 5 field, 6 variable, 7 class, 9 module, 14 keyword,
     * 15 snippet, 22 struct, ... */
    int kind = 0;
    std::string sortText;
    std::string filterText;
    std::string insertText;
    /** insertText or the edit's text is a snippet ($1, ${2:name}) */
    bool snippet = false;
    std::optional<LspTextEdit> textEdit;
    std::vector<LspTextEdit> additionalTextEdits;
    /** Markdown, possibly empty until resolved */
    std::string documentation;
    bool deprecated = false;
    /** As the server sent it, for completionItem/resolve */
    nlohmann::json raw;

    /** What filtering matches against: filterText, or the label */
    const std::string& filterKey() const { return filterText.empty() ? label : filterText; }
    /** What goes into the text: the edit's text, insertText, or the label */
    const std::string& text() const { return textEdit ? textEdit->newText : !insertText.empty() ? insertText : label; }
};

struct CompletionList {
    std::vector<CompletionItem> items;
    /** The server left items out: typing more should ask again */
    bool incomplete = false;
};

/** A completion result: a CompletionList, an array of items, or null */
CompletionList parseCompletionList(const nlohmann::json& result);
CompletionItem parseCompletionItem(const nlohmann::json& item);
/** Adds what completionItem/resolve answered (documentation, detail, additional edits) */
void mergeResolved(CompletionItem& item, const nlohmann::json& resolved);

/** A snippet's text with its placeholders filled in, and where its tab stops are in that text */
struct Snippet {
    std::string text;
    /** [from, to) byte ranges in [text], in the order Tab visits them; $0 (or the end) is last */
    std::vector<std::pair<std::size_t, std::size_t>> stops;
};

/**
 * Expands an LSP snippet: $1 and ${1}, ${1:default} (nested too), ${1|one,two|} (the first choice), $name and
 * ${name:default} (the default; CodeMan knows no variables), and \$ \} \\ escapes
 */
Snippet expandSnippet(const std::string& snippet);

/** One item that matches what's typed, and how well */
struct CompletionMatch {
    std::size_t index;
    int score;
    /** Byte offsets in the label of the matched characters, for bold */
    std::vector<int> positions;
};

/**
 * The items that match [prefix], best first. An empty prefix keeps every item in the server's order (sortText).
 * Otherwise fuzzy matching on filterKey(), then sortText; an exact case-sensitive prefix match gets a bonus
 */
std::vector<CompletionMatch> filterCompletions(const std::vector<CompletionItem>& items, const std::string& prefix);

struct SignatureHelp {
    struct Signature {
        std::string label;
        std::string documentation;
        /** Each parameter's [from, to) in label */
        std::vector<std::pair<std::size_t, std::size_t>> parameters;
    };
    std::vector<Signature> signatures;
    int activeSignature = 0;
    int activeParameter = 0;
};

/** Null or no signatures: nullopt */
std::optional<SignatureHelp> parseSignatureHelp(const nlohmann::json& result);

} // namespace cm
