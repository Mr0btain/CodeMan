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

/** A language: its grammar and highlight query source */
struct LanguageSpec {
    std::string id;
    const TSLanguage* language = nullptr;
    std::string highlightsQuery;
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

    /** Capture names, indexed by HighlightKind */
    const std::vector<std::string>& kinds() const;

    /** Time the last parse took, in milliseconds */
    double lastParseMs() const;

    struct Impl;

private:
    explicit Syntax(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

/** The C++ language, with C's highlights under C++'s */
const LanguageSpec& cppLanguage();

} // namespace cm
