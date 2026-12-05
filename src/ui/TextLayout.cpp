#include "TextLayout.hpp"

#include <algorithm>

namespace cm {

namespace {

bool isContinuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

std::size_t nextColumn(char c, std::size_t column, int tabSize)
{
    return c == '\t' ? (column / std::size_t(tabSize) + 1) * std::size_t(tabSize) : column + 1;
}

} // namespace

std::size_t cellsBefore(std::string_view text, std::size_t byte, int tabSize)
{
    std::size_t column = 0;
    byte = std::min(byte, text.size());
    for (std::size_t i = 0; i < byte; ++i)
        if (!isContinuation(text[i]))
            column = nextColumn(text[i], column, tabSize);
    return column;
}

std::size_t byteAtCells(std::string_view text, std::size_t from, std::size_t to, float target, int tabSize, bool allowEnd)
{
    to = std::min(to, text.size());
    std::size_t column = cellsBefore(text, from, tabSize);
    std::size_t i = from, last = from;
    while (i < to) {
        const std::size_t next = nextColumn(text[i], column, tabSize);
        if (target * 2 < float(column + next))
            return i;
        column = next;
        last = i;
        ++i;
        while (i < text.size() && isContinuation(text[i]))
            ++i;
    }
    return allowEnd ? to : last;
}

LineWrap wrapLine(std::string_view text, std::size_t width, int tabSize)
{
    LineWrap wrap;
    width = std::max<std::size_t>(width, 8);
    // Continuation rows line up with the indentation, unless that leaves less than half a row
    std::size_t indentBytes = 0;
    while (indentBytes < text.size() && (text[indentBytes] == ' ' || text[indentBytes] == '\t'))
        ++indentBytes;
    const std::size_t indent = cellsBefore(text, indentBytes, tabSize);
    wrap.indent = indent * 2 <= width ? indent : 0;

    std::size_t column = 0;       // line cells
    std::size_t rowStartColumn = 0;
    std::size_t rowStart = 0;
    std::size_t breakAt = 0;      // after the last space in this row, 0 if none
    std::size_t breakColumn = 0;
    for (std::size_t i = 0; i < text.size();) {
        std::size_t n = i + 1;
        while (n < text.size() && isContinuation(text[n]))
            ++n;
        const std::size_t next = nextColumn(text[i], column, tabSize);
        const std::size_t room = wrap.starts.size() > 1 ? width - wrap.indent : width;
        if (next - rowStartColumn > room && i > rowStart && i >= indentBytes) {
            // Doesn't fit: break after the last space, or right here inside a long word
            const bool atSpace = breakAt > rowStart;
            rowStart = atSpace ? breakAt : i;
            rowStartColumn = atSpace ? breakColumn : column;
            wrap.starts.push_back(rowStart);
            breakAt = 0;
            continue; // measure this character again on the new row
        }
        column = next;
        if (text[i] == ' ' || text[i] == '\t') {
            breakAt = n;
            breakColumn = column;
        }
        i = n;
    }
    return wrap;
}

// --- RowMap ---

void RowMap::reset(std::size_t lines)
{
    rows_.assign(std::max<std::size_t>(lines, 1), 1);
    dirty_ = true;
}

void RowMap::build() const
{
    if (!dirty_)
        return;
    const std::size_t n = rows_.size();
    tree_.assign(n + 1, 0);
    total_ = 0;
    for (std::size_t i = 0; i < n; ++i) {
        tree_[i + 1] += rows_[i];
        total_ += rows_[i];
        const std::size_t parent = (i + 1) + ((i + 1) & (~(i + 1) + 1));
        if (parent <= n)
            tree_[parent] += tree_[i + 1];
    }
    dirty_ = false;
}

void RowMap::setRows(std::size_t line, std::size_t rows)
{
    if (line >= rows_.size() || rows_[line] == rows)
        return;
    const std::int64_t delta = std::int64_t(rows) - std::int64_t(rows_[line]);
    rows_[line] = std::uint32_t(rows);
    if (dirty_)
        return;
    total_ = std::uint64_t(std::int64_t(total_) + delta);
    for (std::size_t i = line + 1; i < tree_.size(); i += i & (~i + 1))
        tree_[i] = std::uint64_t(std::int64_t(tree_[i]) + delta);
}

void RowMap::replaceLines(std::size_t line, std::size_t removed, std::size_t inserted)
{
    if (removed == inserted)
        return;
    const std::size_t at = std::min(line + 1, rows_.size());
    const std::size_t gone = std::min(removed, rows_.size() - at);
    rows_.erase(rows_.begin() + std::ptrdiff_t(at), rows_.begin() + std::ptrdiff_t(at + gone));
    rows_.insert(rows_.begin() + std::ptrdiff_t(at), inserted, 1);
    dirty_ = true;
}

std::size_t RowMap::totalRows() const
{
    build();
    return std::size_t(total_);
}

std::size_t RowMap::rowOf(std::size_t line) const
{
    build();
    std::uint64_t sum = 0;
    for (std::size_t i = std::min(line, rows_.size()); i > 0; i -= i & (~i + 1))
        sum += tree_[i];
    return std::size_t(sum);
}

std::size_t RowMap::lineAt(std::size_t row) const
{
    build();
    // The largest prefix of lines holding no more than [row] rows
    std::size_t position = 0;
    std::uint64_t remaining = row;
    std::size_t step = 1;
    while (step * 2 <= rows_.size())
        step *= 2;
    for (; step > 0; step /= 2) {
        const std::size_t next = position + step;
        if (next <= rows_.size() && tree_[next] <= remaining) {
            position = next;
            remaining -= tree_[next];
        }
    }
    return std::min(position, rows_.size() - 1);
}

} // namespace cm
