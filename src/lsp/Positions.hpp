#pragma once

// Converting between byte offsets in a TextBuffer and LSP positions (a line, and a character counted in UTF-8 bytes or
// UTF-16 units, whichever the server agreed to)

#include "core/TextBuffer.hpp"
#include "lsp/LspClient.hpp"

#include <algorithm>
#include <string_view>

namespace cm {

/** UTF-16 units in [text] */
inline int utf16Units(std::string_view text)
{
    int units = 0;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const std::size_t length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        units += length == 4 ? 2 : 1;
        i += length;
    }
    return units;
}

/** The byte in [text] that [units] UTF-16 units reach (clamped to its end) */
inline std::size_t bytesOfUtf16(std::string_view text, int units)
{
    std::size_t i = 0;
    int n = 0;
    while (i < text.size() && n < units) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const std::size_t length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        n += length == 4 ? 2 : 1;
        i += length;
    }
    return std::min(i, text.size());
}

inline LspPosition toLspPosition(const TextBuffer& buffer, std::size_t offset, bool utf8)
{
    offset = std::min(offset, buffer.length());
    const std::size_t line = buffer.lineOf(offset);
    const std::size_t start = buffer.lineStart(line);
    if (utf8)
        return {int(line), int(offset - start)};
    return {int(line), utf16Units(buffer.text(start, offset - start))};
}

/** The offset of [position], clamped to the document and to its line */
inline std::size_t fromLspPosition(const TextBuffer& buffer, LspPosition position, bool utf8)
{
    if (position.line < 0)
        return 0;
    if (std::size_t(position.line) >= buffer.lineCount())
        return buffer.length();
    const std::size_t line = std::size_t(position.line);
    const std::size_t start = buffer.lineStart(line);
    const std::size_t length = buffer.lineEnd(line) - start;
    if (utf8)
        return start + std::min<std::size_t>(std::size_t(std::max(0, position.character)), length);
    return start + bytesOfUtf16(buffer.text(start, length), std::max(0, position.character));
}

/** Where [text] ends when it starts at [start] */
inline LspPosition positionAfter(LspPosition start, std::string_view text, bool utf8)
{
    const std::size_t lastBreak = text.rfind('\n');
    if (lastBreak == std::string_view::npos)
        return {start.line, start.character + (utf8 ? int(text.size()) : utf16Units(text))};
    const int lines = int(std::count(text.begin(), text.end(), '\n'));
    const std::string_view tail = text.substr(lastBreak + 1);
    return {start.line + lines, utf8 ? int(tail.size()) : utf16Units(tail)};
}

} // namespace cm
