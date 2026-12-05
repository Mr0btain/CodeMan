#include "TextBuffer.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <utility>

namespace cm {

namespace detail {

std::shared_ptr<TextBlock> TextBlock::frozen(std::string text)
{
    auto block = std::make_shared<TextBlock>();
    block->storage = std::move(text);
    block->data = block->storage.data();
    block->isFrozen = true;
    const char* at = block->data;
    const char* end = at + block->storage.size();
    while ((at = static_cast<const char*>(std::memchr(at, '\n', std::size_t(end - at))))) {
        ++at;
        block->lineStarts.push_back(std::size_t(at - block->data));
    }
    return block;
}

std::shared_ptr<TextBlock> TextBlock::growable(std::size_t capacity)
{
    auto block = std::make_shared<TextBlock>();
    block->storage.reserve(capacity);
    block->data = block->storage.data(); // appending within the capacity never moves it
    return block;
}

std::size_t TextBlock::lineFeeds(std::size_t start, std::size_t length) const
{
    if (isFrozen) {
        // A '\n' at p is inside [start, start + length) when p + 1 is in (start, start + length]
        const auto first = std::upper_bound(lineStarts.begin(), lineStarts.end(), start);
        const auto last = std::upper_bound(first, lineStarts.end(), start + length);
        return std::size_t(last - first);
    }
    std::size_t n = 0;
    const char* at = data + start;
    const char* end = at + length;
    while ((at = static_cast<const char*>(std::memchr(at, '\n', std::size_t(end - at))))) {
        ++at;
        ++n;
    }
    return n;
}

std::size_t TextBlock::afterLineFeed(std::size_t start, std::size_t length, std::size_t nth) const
{
    if (isFrozen) {
        const auto first = std::upper_bound(lineStarts.begin(), lineStarts.end(), start);
        return *(first + std::ptrdiff_t(nth - 1));
    }
    const char* at = data + start;
    const char* end = at + length;
    while ((at = static_cast<const char*>(std::memchr(at, '\n', std::size_t(end - at))))) {
        ++at;
        if (--nth == 0)
            break;
    }
    assert(at);
    return std::size_t(at - data);
}

} // namespace detail

namespace {

using detail::Piece;
using detail::PieceNode;
using detail::PieceRef;

std::size_t lengthOf(const PieceRef& node) { return node ? node->length : 0; }
std::size_t lineFeedsOf(const PieceRef& node) { return node ? node->lineFeeds : 0; }
std::size_t countOf(const PieceRef& node) { return node ? node->count : 0; }

PieceRef make(PieceRef left, PieceRef right, const Piece& piece, std::uint32_t priority)
{
    auto node = std::make_shared<PieceNode>();
    node->length = lengthOf(left) + piece.length + lengthOf(right);
    node->lineFeeds = lineFeedsOf(left) + piece.lineFeeds + lineFeedsOf(right);
    node->count = countOf(left) + 1 + countOf(right);
    node->left = std::move(left);
    node->right = std::move(right);
    node->piece = piece;
    node->priority = priority;
    return node;
}

Piece slice(const Piece& piece, std::size_t from, std::size_t length)
{
    const std::size_t start = piece.start + from;
    // Count the smaller side; the other is the difference
    std::size_t lineFeeds;
    if (length * 2 <= piece.length)
        lineFeeds = piece.block->lineFeeds(start, length);
    else
        lineFeeds = piece.lineFeeds - piece.block->lineFeeds(piece.start, from) -
                    piece.block->lineFeeds(start + length, piece.length - from - length);
    return {piece.block, start, length, lineFeeds};
}

/** Splits [node] into the bytes before [offset] and the rest, cutting a piece in two if the offset falls inside it */
std::pair<PieceRef, PieceRef> split(const PieceRef& node, std::size_t offset)
{
    if (!node)
        return {};
    if (offset == 0)
        return {nullptr, node};
    if (offset >= node->length)
        return {node, nullptr};
    const std::size_t left = lengthOf(node->left);
    const Piece& piece = node->piece;
    if (offset <= left) {
        auto [a, b] = split(node->left, offset);
        return {std::move(a), make(std::move(b), node->right, piece, node->priority)};
    }
    if (offset >= left + piece.length) {
        auto [a, b] = split(node->right, offset - left - piece.length);
        return {make(node->left, std::move(a), piece, node->priority), std::move(b)};
    }
    const std::size_t within = offset - left;
    const Piece head = slice(piece, 0, within);
    const Piece tail{piece.block, piece.start + within, piece.length - within, piece.lineFeeds - head.lineFeeds};
    return {make(node->left, nullptr, head, node->priority), make(nullptr, node->right, tail, node->priority)};
}

PieceRef merge(const PieceRef& a, const PieceRef& b)
{
    if (!a)
        return b;
    if (!b)
        return a;
    if (a->priority > b->priority)
        return make(a->left, merge(a->right, b), a->piece, a->priority);
    return make(merge(a, b->left), b->right, b->piece, b->priority);
}

const Piece* rightmost(const PieceRef& node)
{
    const PieceNode* at = node.get();
    if (!at)
        return nullptr;
    while (at->right)
        at = at->right.get();
    return &at->piece;
}

/** [node] with its last piece replaced */
PieceRef replaceRightmost(const PieceRef& node, const Piece& piece)
{
    if (!node->right)
        return make(node->left, nullptr, piece, node->priority);
    return make(node->left, replaceRightmost(node->right, piece), node->piece, node->priority);
}

/** The piece holding [offset] (< length), with the offset its piece starts at and the line breaks before it */
struct Found {
    const Piece* piece;
    std::size_t start;
    std::size_t lineFeedsBefore;
};

Found findOffset(const PieceRef& root, std::size_t offset)
{
    const PieceNode* at = root.get();
    std::size_t start = 0, lineFeeds = 0;
    while (at) {
        const std::size_t left = lengthOf(at->left);
        if (offset < left) {
            at = at->left.get();
            continue;
        }
        if (offset < left + at->piece.length)
            return {&at->piece, start + left, lineFeeds + lineFeedsOf(at->left)};
        offset -= left + at->piece.length;
        start += left + at->piece.length;
        lineFeeds += lineFeedsOf(at->left) + at->piece.lineFeeds;
        at = at->right.get();
    }
    return {nullptr, start, lineFeeds};
}

} // namespace

// --- Reading ---

TextSnapshot::TextSnapshot() = default;

std::size_t TextSnapshot::length() const { return lengthOf(root_); }

std::size_t TextSnapshot::lineCount() const { return lineFeedsOf(root_) + 1; }

std::size_t TextSnapshot::pieceCount() const { return countOf(root_); }

std::size_t TextSnapshot::lineStart(std::size_t line) const
{
    if (line == 0)
        return 0;
    if (line > lineFeedsOf(root_))
        return length();
    // Find the line-th '\n'
    const PieceNode* at = root_.get();
    std::size_t nth = line, offset = 0;
    while (at) {
        const std::size_t leftFeeds = lineFeedsOf(at->left);
        if (nth <= leftFeeds) {
            at = at->left.get();
            continue;
        }
        nth -= leftFeeds;
        offset += lengthOf(at->left);
        const Piece& piece = at->piece;
        if (nth <= piece.lineFeeds)
            return offset + piece.block->afterLineFeed(piece.start, piece.length, nth) - piece.start;
        nth -= piece.lineFeeds;
        offset += piece.length;
        at = at->right.get();
    }
    return length();
}

std::size_t TextSnapshot::lineEnd(std::size_t line) const
{
    const std::size_t start = lineStart(line);
    std::size_t end = line + 1 < lineCount() ? lineStart(line + 1) - 1 : length();
    if (end > start && at(end - 1) == '\r')
        --end;
    return end;
}

std::string TextSnapshot::lineText(std::size_t line) const
{
    const std::size_t start = lineStart(line);
    return text(start, lineEnd(line) - start);
}

std::size_t TextSnapshot::lineOf(std::size_t offset) const
{
    if (offset >= length())
        return lineFeedsOf(root_);
    const Found found = findOffset(root_, offset);
    const Piece& piece = *found.piece;
    return found.lineFeedsBefore + piece.block->lineFeeds(piece.start, offset - found.start);
}

std::string_view TextSnapshot::chunkAt(std::size_t offset) const
{
    if (offset >= length())
        return {};
    const Found found = findOffset(root_, offset);
    const Piece& piece = *found.piece;
    const std::size_t into = offset - found.start;
    return {piece.block->data + piece.start + into, piece.length - into};
}

char TextSnapshot::at(std::size_t offset) const
{
    const std::string_view chunk = chunkAt(offset);
    return chunk.empty() ? '\0' : chunk.front();
}

std::string TextSnapshot::text(std::size_t offset, std::size_t count) const
{
    std::string out;
    const std::size_t end = offset + std::min(count, length() - std::min(offset, length()));
    out.reserve(end > offset ? end - offset : 0);
    while (offset < end) {
        std::string_view chunk = chunkAt(offset);
        chunk = chunk.substr(0, end - offset);
        out.append(chunk);
        offset += chunk.size();
    }
    return out;
}

// --- Editing ---

TextBuffer::TextBuffer(std::string text)
{
    auto original = detail::TextBlock::frozen(std::move(text));
    if (!original->storage.empty()) {
        const Piece piece{original.get(), 0, original->storage.size(), original->lineStarts.size()};
        root_ = make(nullptr, nullptr, piece, nextPriority());
    }
    blocks_.push_back(std::move(original));
}

std::uint32_t TextBuffer::nextPriority()
{
    // xorshift32: the treap only needs priorities that look random
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return seed_;
}

void TextBuffer::insertPiece(std::size_t offset, std::string_view text)
{
    offset = std::min(offset, length());
    auto [before, after] = split(root_, offset);

    // Store the text: append to the current growable block, or give a big paste a block of its own
    detail::TextBlock* block = nullptr;
    std::size_t start = 0;
    if (text.size() > blockSize) {
        auto frozen = detail::TextBlock::frozen(std::string(text));
        block = frozen.get();
        blocks_.push_back(std::move(frozen));
        const Piece piece{block, 0, text.size(), block->lineStarts.size()};
        root_ = merge(merge(before, make(nullptr, nullptr, piece, nextPriority())), after);
        return;
    }
    if (blocks_.back()->isFrozen || blocks_.back()->room() < text.size())
        blocks_.push_back(detail::TextBlock::growable(blockSize));
    block = blocks_.back().get();
    start = block->storage.size();
    block->storage.append(text);
    const std::size_t lineFeeds = block->lineFeeds(start, text.size());

    // Typing: the piece just before ends where this text starts in the same block, so it just grows
    if (const Piece* last = rightmost(before); last && last->block == block && last->start + last->length == start) {
        const Piece grown{block, last->start, last->length + text.size(), last->lineFeeds + lineFeeds};
        root_ = merge(replaceRightmost(before, grown), after);
        return;
    }
    const Piece piece{block, start, text.size(), lineFeeds};
    root_ = merge(merge(before, make(nullptr, nullptr, piece, nextPriority())), after);
}

void TextBuffer::erasePieces(std::size_t offset, std::size_t count)
{
    auto [before, rest] = split(root_, offset);
    auto [gone, after] = split(rest, count);
    root_ = merge(before, after);
}

void TextBuffer::insert(std::size_t offset, std::string_view text)
{
    if (text.empty())
        return;
    insertPiece(offset, text);
    ++version_;
}

void TextBuffer::erase(std::size_t offset, std::size_t count)
{
    const std::size_t end = std::min(offset + count, length());
    if (offset >= end)
        return;
    erasePieces(offset, end - offset);
    ++version_;
}

void TextBuffer::replace(std::size_t offset, std::size_t count, std::string_view text)
{
    const std::size_t end = std::min(offset + count, length());
    if (offset >= end && text.empty())
        return;
    if (offset < end)
        erasePieces(offset, end - offset);
    if (!text.empty())
        insertPiece(offset, text);
    ++version_;
}

} // namespace cm
