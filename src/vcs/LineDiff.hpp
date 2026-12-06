#pragma once

// Which lines of a text changed from an older version of it: for the editor's gutter markers (changed since the last
// commit) and, later, the diff viewer. A Myers diff over whole lines, after the lines both share at the start and
// the end are set aside. Past [maxEdits] differences it stops and calls the rest one change.

#include <cstddef>
#include <string_view>
#include <vector>

namespace cm {

struct LineChange {
    enum class Kind { Added, Modified, Deleted };
    Kind kind = Kind::Modified;
    /** Lines of the new text: [line, line + count). A deletion has count 0 and sits before [line] */
    std::size_t line = 0;
    std::size_t count = 0;
    /** Lines of the old text it replaces: [baseLine, baseLine + baseCount) */
    std::size_t baseLine = 0;
    std::size_t baseCount = 0;
    bool operator==(const LineChange&) const = default;
};

/** [text] split into lines; a "\r" before a "\n" isn't part of its line, and a last empty line after "\n" isn't one */
std::vector<std::string_view> splitLines(std::string_view text);

std::vector<LineChange> diffLines(std::string_view base, std::string_view text, std::size_t maxEdits = 1000);

} // namespace cm
