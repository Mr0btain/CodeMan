#pragma once

// A document's text: a piece table over the file as loaded (never copied or changed) and append-only blocks of
// everything typed since. Lines are found through per-buffer line-start tables plus prefix sums over the pieces.
//
// Phase 0 keeps the pieces in a vector, so an edit costs O(pieces). Phase 2 swaps in a balanced piece tree with the
// same interface, for heavy editing of big files.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

namespace detail {
/** Stored text. Never reallocated once made, so snapshots can point into it while more is appended */
struct TextBlock {
    std::string text;
    /** Offsets just after each '\n' */
    std::vector<std::size_t> lineStarts;
    void append(std::string_view more);
    /** '\n' bytes in [start, start + length) */
    std::size_t lineFeeds(std::size_t start, std::size_t length) const;
};
} // namespace detail

/**
 * The text at one moment, readable from any thread while the buffer goes on changing. Cheap to make: it copies the
 * piece list, not the text
 */
class TextSnapshot {
public:
    std::size_t length() const { return lengthBefore_.empty() ? 0 : lengthBefore_.back(); }
    /** Same as TextBuffer::chunkAt */
    std::string_view chunkAt(std::size_t offset) const;
    std::uint64_t version() const { return version_; }

private:
    friend class TextBuffer;
    std::vector<std::string_view> pieces_;
    std::vector<std::size_t> lengthBefore_;
    std::vector<std::shared_ptr<const detail::TextBlock>> keep_;
    std::uint64_t version_ = 0;
};

class TextBuffer {
public:
    explicit TextBuffer(std::string text = {});

    /** Size in bytes (UTF-8) */
    std::size_t length() const;
    /** Lines, counting the empty one after a final line break */
    std::size_t lineCount() const;

    /** Byte offset of a line's first character */
    std::size_t lineStart(std::size_t line) const;
    /** Byte offset of a line's end, before its "\n" (and before a "\r" of "\r\n") */
    std::size_t lineEnd(std::size_t line) const;
    /** A line's text without its line break */
    std::string lineText(std::size_t line) const;
    /** The line holding a byte offset */
    std::size_t lineOf(std::size_t offset) const;

    std::string text(std::size_t offset, std::size_t count) const;
    std::string text() const { return text(0, length()); }

    void insert(std::size_t offset, std::string_view text);
    void erase(std::size_t offset, std::size_t count);

    /** The longest run of bytes stored together from [offset] on, for tree-sitter's reader. Empty at the end */
    std::string_view chunkAt(std::size_t offset) const;

    /** Changes on every edit */
    std::uint64_t version() const { return version_; }

    /** The text as it is now, for a worker thread (a background parse) */
    TextSnapshot snapshot() const;

    std::size_t pieceCount() const { return pieces_.size(); }

private:
    struct Piece {
        std::uint32_t block; // 0 the file as loaded, then blocks of typed text
        std::size_t start;
        std::size_t length;
        std::size_t lineFeeds;
    };
    /** Typed text goes into blocks this big; a bigger paste gets a block of its own */
    static constexpr std::size_t blockSize = 64 * 1024;

    std::vector<std::shared_ptr<detail::TextBlock>> blocks_;
    std::vector<Piece> pieces_;
    // Prefix sums over pieces_ (size pieces_ + 1), rebuilt on the first lookup after an edit
    mutable std::vector<std::size_t> lengthBefore_;
    mutable std::vector<std::size_t> lineFeedsBefore_;
    mutable bool dirty_ = true;
    std::uint64_t version_ = 0;

    void index() const;
    /** The piece holding [offset] (pieces_.size() at the end) */
    std::size_t pieceAt(std::size_t offset) const;
    /** Splits so a piece starts exactly at [offset]; returns its index */
    std::size_t splitAt(std::size_t offset);
    Piece makePiece(std::uint32_t block, std::size_t start, std::size_t length) const;
    /** Stores [text]; returns its block and start */
    std::pair<std::uint32_t, std::size_t> store(std::string_view text);
};

} // namespace cm
