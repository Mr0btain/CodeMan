#include "TextBuffer.hpp"

#include <algorithm>
#include <cassert>

namespace cm {

namespace detail {

void TextBlock::append(std::string_view more)
{
    const std::size_t base = text.size();
    text.append(more);
    for (std::size_t i = 0; i < more.size(); ++i)
        if (more[i] == '\n')
            lineStarts.push_back(base + i + 1);
}

std::size_t TextBlock::lineFeeds(std::size_t start, std::size_t length) const
{
    // A '\n' at p is inside [start, start + length) when p + 1 is in (start, start + length]
    const auto first = std::upper_bound(lineStarts.begin(), lineStarts.end(), start);
    const auto last = std::upper_bound(first, lineStarts.end(), start + length);
    return std::size_t(last - first);
}

} // namespace detail

std::string_view TextSnapshot::chunkAt(std::size_t offset) const
{
    if (offset >= length())
        return {};
    const auto it = std::upper_bound(lengthBefore_.begin(), lengthBefore_.end() - 1, offset);
    const std::size_t i = std::size_t(it - lengthBefore_.begin()) - 1;
    return pieces_[i].substr(offset - lengthBefore_[i]);
}

TextBuffer::TextBuffer(std::string text)
{
    auto original = std::make_shared<detail::TextBlock>();
    original->text = std::move(text);
    for (std::size_t i = 0; i < original->text.size(); ++i)
        if (original->text[i] == '\n')
            original->lineStarts.push_back(i + 1);
    blocks_.push_back(std::move(original));
    if (!blocks_[0]->text.empty())
        pieces_.push_back(makePiece(0, 0, blocks_[0]->text.size()));
}

TextBuffer::Piece TextBuffer::makePiece(std::uint32_t block, std::size_t start, std::size_t length) const
{
    return {block, start, length, blocks_[block]->lineFeeds(start, length)};
}

std::pair<std::uint32_t, std::size_t> TextBuffer::store(std::string_view text)
{
    detail::TextBlock* last = blocks_.size() > 1 ? blocks_.back().get() : nullptr;
    // Appending must never reallocate a block: snapshots point into it
    if (!last || last->text.capacity() - last->text.size() < text.size()) {
        auto block = std::make_shared<detail::TextBlock>();
        block->text.reserve(std::max(blockSize, text.size()));
        blocks_.push_back(std::move(block));
        last = blocks_.back().get();
    }
    const std::size_t start = last->text.size();
    last->append(text);
    return {std::uint32_t(blocks_.size() - 1), start};
}

TextSnapshot TextBuffer::snapshot() const
{
    index();
    TextSnapshot snapshot;
    snapshot.pieces_.reserve(pieces_.size());
    for (const Piece& piece : pieces_)
        snapshot.pieces_.push_back(std::string_view(blocks_[piece.block]->text.data() + piece.start, piece.length));
    snapshot.lengthBefore_ = lengthBefore_;
    snapshot.keep_.assign(blocks_.begin(), blocks_.end());
    snapshot.version_ = version_;
    return snapshot;
}

void TextBuffer::index() const
{
    if (!dirty_)
        return;
    lengthBefore_.resize(pieces_.size() + 1);
    lineFeedsBefore_.resize(pieces_.size() + 1);
    lengthBefore_[0] = 0;
    lineFeedsBefore_[0] = 0;
    for (std::size_t i = 0; i < pieces_.size(); ++i) {
        lengthBefore_[i + 1] = lengthBefore_[i] + pieces_[i].length;
        lineFeedsBefore_[i + 1] = lineFeedsBefore_[i] + pieces_[i].lineFeeds;
    }
    dirty_ = false;
}

std::size_t TextBuffer::length() const
{
    index();
    return lengthBefore_.back();
}

std::size_t TextBuffer::lineCount() const
{
    index();
    return lineFeedsBefore_.back() + 1;
}

std::size_t TextBuffer::pieceAt(std::size_t offset) const
{
    index();
    // The last piece whose start is at or before offset
    const auto it = std::upper_bound(lengthBefore_.begin(), lengthBefore_.end() - 1, offset);
    const std::size_t i = std::size_t(it - lengthBefore_.begin()) - 1;
    return offset >= lengthBefore_.back() ? pieces_.size() : i;
}

std::size_t TextBuffer::lineStart(std::size_t line) const
{
    if (line == 0)
        return 0;
    index();
    if (line > lineFeedsBefore_.back())
        return length();
    // The first piece in which the line-th '\n' falls
    const auto it = std::lower_bound(lineFeedsBefore_.begin() + 1, lineFeedsBefore_.end(), line);
    const std::size_t i = std::size_t(it - lineFeedsBefore_.begin()) - 1;
    const Piece& piece = pieces_[i];
    const detail::TextBlock& buffer = *blocks_[piece.block];
    const std::size_t nth = line - lineFeedsBefore_[i]; // 1-based, within this piece
    const auto first = std::upper_bound(buffer.lineStarts.begin(), buffer.lineStarts.end(), piece.start);
    const std::size_t after = *(first + std::ptrdiff_t(nth - 1));
    return lengthBefore_[i] + (after - piece.start);
}

std::size_t TextBuffer::lineEnd(std::size_t line) const
{
    std::size_t end = line + 1 < lineCount() ? lineStart(line + 1) - 1 : length();
    if (end > lineStart(line) && chunkAt(end - 1).front() == '\r')
        --end;
    return end;
}

std::string TextBuffer::lineText(std::size_t line) const
{
    const std::size_t start = lineStart(line);
    return text(start, lineEnd(line) - start);
}

std::size_t TextBuffer::lineOf(std::size_t offset) const
{
    index();
    offset = std::min(offset, length());
    const std::size_t i = pieceAt(offset);
    if (i == pieces_.size())
        return lineFeedsBefore_.back();
    const Piece& piece = pieces_[i];
    return lineFeedsBefore_[i] + blocks_[piece.block]->lineFeeds(piece.start, offset - lengthBefore_[i]);
}

std::string_view TextBuffer::chunkAt(std::size_t offset) const
{
    const std::size_t i = pieceAt(offset);
    if (i == pieces_.size())
        return {};
    const Piece& piece = pieces_[i];
    const std::size_t into = offset - lengthBefore_[i];
    return std::string_view(blocks_[piece.block]->text).substr(piece.start + into, piece.length - into);
}

std::string TextBuffer::text(std::size_t offset, std::size_t count) const
{
    std::string out;
    const std::size_t end = std::min(offset + count, length());
    out.reserve(end > offset ? end - offset : 0);
    while (offset < end) {
        std::string_view chunk = chunkAt(offset);
        chunk = chunk.substr(0, end - offset);
        out.append(chunk);
        offset += chunk.size();
    }
    return out;
}

std::size_t TextBuffer::splitAt(std::size_t offset)
{
    const std::size_t i = pieceAt(offset);
    if (i == pieces_.size() || lengthBefore_[i] == offset)
        return i;
    const Piece piece = pieces_[i];
    const std::size_t left = offset - lengthBefore_[i];
    pieces_[i] = makePiece(piece.block, piece.start, left);
    pieces_.insert(pieces_.begin() + std::ptrdiff_t(i + 1),
                   makePiece(piece.block, piece.start + left, piece.length - left));
    dirty_ = true;
    return i + 1;
}

void TextBuffer::insert(std::size_t offset, std::string_view text)
{
    if (text.empty())
        return;
    offset = std::min(offset, length());
    const auto [block, start] = store(text);
    ++version_;

    // Typing: the piece just before the caret ends where its block ended, so it just grows
    if (offset > 0) {
        const std::size_t before = pieceAt(offset - 1);
        Piece& piece = pieces_[before];
        if (piece.block == block && lengthBefore_[before] + piece.length == offset && piece.start + piece.length == start) {
            piece.length += text.size();
            piece.lineFeeds = blocks_[block]->lineFeeds(piece.start, piece.length);
            dirty_ = true;
            return;
        }
    }
    const std::size_t at = splitAt(offset);
    pieces_.insert(pieces_.begin() + std::ptrdiff_t(at), makePiece(block, start, text.size()));
    dirty_ = true;
}

void TextBuffer::erase(std::size_t offset, std::size_t count)
{
    const std::size_t end = std::min(offset + count, length());
    if (offset >= end)
        return;
    const std::size_t first = splitAt(offset);
    const std::size_t last = splitAt(end);
    pieces_.erase(pieces_.begin() + std::ptrdiff_t(first), pieces_.begin() + std::ptrdiff_t(last));
    dirty_ = true;
    ++version_;
}

} // namespace cm
