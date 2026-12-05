#pragma once

// Syntax for one document through tree-sitter: a tree kept up to date with each edit, and highlight spans for a byte
// range from a highlights.scm query.
//
// tree-sitter's incremental reparse still costs time in proportion to the file (about 60 ms for a million lines), so
// documents parse in the background (startBackground). An edit shifts the current tree at once, which keeps the
// highlights on their tokens; a worker reparses from a snapshot of the text, and the new tree replaces it when it
// arrives. Typing never waits for the parser.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct TSLanguage;

namespace cm {

class TextBuffer;

/** What a span of text is, from the query's capture names ("keyword", "function.call", ...). Index into kinds() */
using HighlightKind = std::uint16_t;

struct HighlightSpan {
    std::size_t start; // byte offsets in the document
    std::size_t end;
    HighlightKind kind;
};

/** A language: its grammar and query sources. The folds and outline queries are optional */
struct LanguageSpec {
    std::string id;
    const TSLanguage* language = nullptr;
    std::string highlightsQuery;
    std::string foldsQuery;
    std::string outlineQuery;
    std::string indentsQuery;
};

/** A region that folds, from the folds query: lines strictly between its first and last are what hide */
struct FoldRange {
    std::size_t startLine;
    std::size_t endLine;
    bool operator==(const FoldRange&) const = default;
};

/** One item for the Structure window, from the outline query */
struct OutlineItem {
    std::string name;
    /** Words shown before the name ("class", "#define"); may be empty */
    std::string context;
    /** From the capture's name, @item.<kind>: "class", "function", "field", ... */
    std::string kind;
    std::size_t start = 0, end = 0; // the whole item, bytes
    std::size_t nameStart = 0;      // where the caret goes
    /** How many items hold this one */
    int depth = 0;
};

/** One edit, in the byte and row/column terms tree-sitter wants. Make it with describeEdit before changing the buffer */
struct SyntaxEdit {
    std::uint32_t startByte, oldEndByte, newEndByte;
    std::uint32_t startRow, startColumn;
    std::uint32_t oldEndRow, oldEndColumn;
    std::uint32_t newEndRow, newEndColumn;
};

/** Describes replacing [offset, offset + removed) with [inserted]; call before the buffer changes */
SyntaxEdit describeEdit(const TextBuffer& buffer, std::size_t offset, std::size_t removed, std::string_view inserted);

class Syntax {
public:
    /** Null if the query doesn't compile (the error is logged) */
    static std::unique_ptr<Syntax> create(const LanguageSpec& spec);
    ~Syntax();

    /** Runs a task on the UI thread (tmui::App::post) */
    using Poster = std::function<void(std::function<void()>)>;

    /** Parses the whole buffer here and now; edits then reparse here and now too. For tests and small files */
    void parse(const TextBuffer& buffer);
    /**
     * Parses [buffer] on a worker thread from now on, starting with a full parse. [buffer] must outlive this.
     * [updated] runs on the UI thread each time a newer tree is in place: redraw then
     */
    void startBackground(const TextBuffer& buffer, Poster post, std::function<void()> updated);

    bool hasTree() const;
    /** Whether a newer tree is on its way */
    bool parsing() const;

    /** Shifts the tree for an edit, then reparses (here, or in the background) */
    void edit(const SyntaxEdit& edit, const TextBuffer& after);

    /** Highlight spans overlapping [start, end), sorted by start, nested ones after the ones holding them. Paint them in order */
    std::vector<HighlightSpan> highlights(const TextBuffer& buffer, std::size_t start, std::size_t end) const;

    /**
     * Regions that fold, by first line; one per first line (the largest), as of the last parse. Empty without a folds
     * query. In the background they're found on the parse thread, so they're ready when [updated] runs
     */
    const std::vector<FoldRange>& folds() const;
    /** Items in document order, for the Structure window, found now. Empty without an outline query */
    std::vector<OutlineItem> outline(const TextBuffer& buffer) const;
    /** While wanted, background parses find the outline too, on their thread; lastOutline() is the latest */
    void setWantOutline(bool want);
    const std::vector<OutlineItem>& lastOutline() const;
    /** Whether the last background parse brought a new lastOutline() */
    bool outlineFound() const;
    bool hasFolds() const;
    bool hasOutline() const;
    /** Whether the language has an indents query (compiled when first asked for) */
    bool hasIndents() const;

    /**
     * The indentation for a line from the indents query, or nothing when the tree can't say: no query or tree yet, a
     * parse on its way (the tree doesn't know the latest edits), a syntax error there, or inside a comment or string.
     *
     * The line starts at [boundary]: for Enter, where the line break goes (the text before it stays above); for
     * re-indenting, the line's start. [content] is where the line's own text starts, or npos for an empty line.
     * [unit] is one level. [indentOf] gives a line's indentation, as re-indented so far.
     */
    std::optional<std::string> indentFor(const TextBuffer& buffer, std::size_t boundary, std::size_t content,
                                         const std::string& unit,
                                         const std::function<std::string(std::size_t line)>& indentOf) const;

    /** Capture names, indexed by HighlightKind */
    const std::vector<std::string>& kinds() const;

    /** Time the last parse took, in milliseconds */
    double lastParseMs() const;

    struct Impl;

private:
    explicit Syntax(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

/** The C++ language from the built-in cpp pack, with C's highlights under C++'s (defined in ext/Packs.cpp) */
const LanguageSpec& cppLanguage();

} // namespace cm
