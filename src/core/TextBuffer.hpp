#pragma once

// A document's text: a piece tree, the design VS Code uses. The file as loaded is one block that is never copied or
// changed; everything typed or pasted afterwards is appended to blocks of its own. The text is a sequence of pieces,
// each a span of one block, kept in a balanced tree (a treap) whose nodes also sum their subtree's bytes and line
// breaks. Finding an offset or a line, inserting and erasing all cost O(log pieces).
//
// The tree is persistent: an edit copies the O(log n) nodes on its path and shares the rest. So a snapshot is just
// the root, made in O(1), and stays readable from any thread while the buffer goes on changing.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

namespace detail {

/** Stored text. Its bytes never move once written, so pieces (and snapshots on other threads) can point into them */
struct TextBlock {
    /** A block holding [text] for good: its line starts are indexed, and nothing is ever appended */
    static std::shared_ptr<TextBlock> frozen(std::string text);
    /** An empty block that typed text is appended to, up to [capacity] bytes */
    static std::shared_ptr<TextBlock> growable(std::size_t capacity);

    /** The bytes. Set when the block is made and never changed, so any thread may read it */
    const char* data = nullptr;
    /** Offsets just after each '\n'. Only for frozen blocks: a growable one isn't indexed (its pieces are small) */
    std::vector<std::size_t> lineStarts;
    bool isFrozen = false;

    // The writer's side: only the buffer that owns the block touches these
    std::string storage;
    std::size_t room() const { return storage.capacity() - storage.size(); }

    /** '\n' bytes in [start, start + length) */
    std::size_t lineFeeds(std::size_t start, std::size_t length) const;
    /** The offset just after the [nth] (1-based) '\n' in [start, start + length); it must be there */
    std::size_t afterLineFeed(std::size_t start, std::size_t length, std::size_t nth) const;
};

struct Piece {
    const TextBlock* block;
    std::size_t start;
    std::size_t length;
    std::size_t lineFeeds;
};

struct PieceNode;
using PieceRef = std::shared_ptr<const PieceNode>;

struct PieceNode {
    PieceRef left, right;
    Piece piece;
    std::uint32_t priority;
    // Sums over the subtree
    std::size_t length;
    std::size_t lineFeeds;
    std::size_t count;
};

} // namespace detail

/**
 * The text at one moment. Reading only; readable from any thread, and unaffected by later edits to the buffer it came
 * from. TextBuffer is one of these plus editing
 */
class TextSnapshot {
public:
    TextSnapshot();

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
    /** The byte at [offset], or 0 past the end */
    char at(std::size_t offset) const;

    /** The longest run of bytes stored together from [offset] on, for tree-sitter's reader. Empty at the end */
    std::string_view chunkAt(std::size_t offset) const;

    /** Changes on every edit */
    std::uint64_t version() const { return version_; }

    std::size_t pieceCount() const;

protected:
    detail::PieceRef root_;
    /** Keeps the blocks the pieces point into alive */
    std::vector<std::shared_ptr<detail::TextBlock>> blocks_;
    std::uint64_t version_ = 0;
};

class TextBuffer : public TextSnapshot {
public:
    explicit TextBuffer(std::string text = {});

    void insert(std::size_t offset, std::string_view text);
    void erase(std::size_t offset, std::size_t count);
    /** erase then insert, as one version step */
    void replace(std::size_t offset, std::size_t count, std::string_view text);

    /** The text as it is now, for a worker thread (a background parse). O(1) */
    TextSnapshot snapshot() const { return *this; }

private:
    /** Typed text goes into blocks this big; a bigger paste gets a frozen block of its own */
    static constexpr std::size_t blockSize = 64 * 1024;

    void insertPiece(std::size_t offset, std::string_view text);
    void erasePieces(std::size_t offset, std::size_t count);
    std::uint32_t nextPriority();

    std::uint32_t seed_ = 0x9E3779B9u;
};

} // namespace cm
