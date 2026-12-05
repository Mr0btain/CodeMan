#pragma once

// The editor's monospace layout, apart from drawing: columns (cells) in a line, soft-wrapping a line into rows, and
// the map between lines and rows for the whole document.
//
// Every character is one cell and a tab goes to the next tab stop, counted from the line's start even on a wrapped
// row, so wrapping never moves a tab stop.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace cm {

/** The column (in cells) where byte [byte] of [text] starts */
std::size_t cellsBefore(std::string_view text, std::size_t byte, int tabSize);

/**
 * The byte in [from, to] of [text] closest to [column] (line cells): past the middle of a character, the one after
 * it. [to] itself only if [allowEnd]
 */
std::size_t byteAtCells(std::string_view text, std::size_t from, std::size_t to, float column, int tabSize, bool allowEnd);

/** How a line wraps: the byte each row starts at (the first is 0), and how far rows after the first are indented */
struct LineWrap {
    std::vector<std::size_t> starts{0};
    std::size_t indent = 0;
    std::size_t rows() const { return starts.size(); }
    std::size_t end(std::size_t row, std::size_t lineLength) const { return row + 1 < starts.size() ? starts[row + 1] : lineLength; }
};

/**
 * Breaks [text] into rows of at most [width] cells, after a space where there is one and anywhere else when a word
 * is longer than a row. Rows after the first line up with the line's indentation, when that leaves room
 */
LineWrap wrapLine(std::string_view text, std::size_t width, int tabSize);

/**
 * Rows per line for the whole document, with prefix sums (a Fenwick tree) so line to row and row to line are both
 * O(log lines). Unused (every line one row) when wrapping is off and nothing is folded. A line hidden in a fold has
 * no rows
 */
class RowMap {
public:
    /** [lines] lines of one row each */
    void reset(std::size_t lines);
    std::size_t lineCount() const { return rows_.size(); }
    void setRows(std::size_t line, std::size_t rows);
    std::size_t rows(std::size_t line) const { return rows_[line]; }
    /** [removed] lines after [line] went away and [inserted] new ones (one row each) took their place */
    void replaceLines(std::size_t line, std::size_t removed, std::size_t inserted);

    std::size_t totalRows() const;
    /** The first row of [line] */
    std::size_t rowOf(std::size_t line) const;
    /** The line [row] belongs to */
    std::size_t lineAt(std::size_t row) const;

private:
    void build() const;

    std::vector<std::uint32_t> rows_;
    mutable std::vector<std::uint64_t> tree_; // 1-based Fenwick tree over rows_
    mutable bool dirty_ = true;
    mutable std::uint64_t total_ = 0;
};

} // namespace cm
