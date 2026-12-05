#include "core/TextBuffer.hpp"

#include <doctest/doctest.h>

#include <random>
#include <string>

using cm::TextBuffer;

namespace {

/** Every line lookup on [buffer] agrees with the plain string [text] */
void checkLines(const TextBuffer& buffer, const std::string& text)
{
    REQUIRE(buffer.text() == text);
    std::size_t line = 0, start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            CHECK(buffer.lineStart(line) == start);
            std::string expected = text.substr(start, i - start);
            if (!expected.empty() && expected.back() == '\r')
                expected.pop_back();
            CHECK(buffer.lineText(line) == expected);
            ++line;
            start = i + 1;
        }
    }
    CHECK(buffer.lineCount() == line);
    for (std::size_t i = 0; i <= text.size(); i += 3) {
        std::size_t expected = 0;
        for (std::size_t j = 0; j < i; ++j)
            expected += text[j] == '\n';
        CHECK(buffer.lineOf(i) == expected);
    }
}

} // namespace

TEST_CASE("an empty buffer has one empty line")
{
    TextBuffer buffer;
    CHECK(buffer.length() == 0);
    CHECK(buffer.lineCount() == 1);
    CHECK(buffer.lineText(0).empty());
    CHECK(buffer.chunkAt(0).empty());
}

TEST_CASE("lines of the original text")
{
    const std::string text = "int main() {\n    return 0;\n}\n";
    checkLines(TextBuffer(text), text);
}

TEST_CASE("CRLF line ends are not part of the line")
{
    TextBuffer buffer("a\r\nbc\r\n");
    CHECK(buffer.lineText(0) == "a");
    CHECK(buffer.lineEnd(0) == 1);
    CHECK(buffer.lineText(1) == "bc");
    CHECK(buffer.lineCount() == 3);
}

TEST_CASE("typing extends one piece")
{
    TextBuffer buffer("ab\ncd");
    buffer.insert(2, "x");
    buffer.insert(3, "y");
    buffer.insert(4, "\nz");
    CHECK(buffer.text() == "abxy\nz\ncd");
    CHECK(buffer.pieceCount() == 3);
    checkLines(buffer, "abxy\nz\ncd");
}

TEST_CASE("inserts and erases agree with std::string")
{
    std::mt19937 random(1234);
    std::string text = "first line\nsecond\n\nfourth line here\nlast";
    TextBuffer buffer(text);
    const char* pieces[] = {"x", "\n", "hello\nworld", "", "\n\n", "tab\there"};
    for (int i = 0; i < 400; ++i) {
        const std::size_t at = random() % (text.size() + 1);
        if (random() % 3 == 0 && !text.empty()) {
            const std::size_t count = std::min<std::size_t>(random() % 6, text.size() - at);
            buffer.erase(at, count);
            text.erase(at, count);
        } else {
            const char* piece = pieces[random() % std::size(pieces)];
            buffer.insert(at, piece);
            text.insert(at, piece);
        }
        if (i % 40 == 0)
            checkLines(buffer, text);
    }
    checkLines(buffer, text);
}

TEST_CASE("chunks cover the text without gaps")
{
    TextBuffer buffer("hello world");
    buffer.insert(5, ",");
    buffer.erase(0, 1);
    buffer.insert(0, "J");
    std::string joined;
    for (std::size_t at = 0; at < buffer.length();) {
        const auto chunk = buffer.chunkAt(at);
        REQUIRE(!chunk.empty());
        joined += chunk;
        at += chunk.size();
    }
    CHECK(joined == "Jello, world");
}

TEST_CASE("a snapshot keeps its text while the buffer changes")
{
    TextBuffer buffer("one\ntwo\n");
    buffer.insert(3, " more");
    const cm::TextSnapshot snapshot = buffer.snapshot();
    // Enough typing to fill several blocks, so the snapshot's block can't be moved under it
    for (int i = 0; i < 20000; ++i)
        buffer.insert(buffer.length(), "typing ");
    buffer.erase(0, 4);

    std::string read;
    for (std::size_t at = 0; at < snapshot.length();) {
        const auto chunk = snapshot.chunkAt(at);
        REQUIRE(!chunk.empty());
        read += chunk;
        at += chunk.size();
    }
    CHECK(read == "one more\ntwo\n");
    CHECK(buffer.text(0, 9) == "more\ntwo\n");
}

TEST_CASE("thousands of scattered edits keep the tree's sums right")
{
    std::mt19937 random(99);
    std::string text;
    for (int i = 0; i < 2000; ++i)
        text += "line " + std::to_string(i) + (i % 7 ? "\n" : "\r\n");
    TextBuffer buffer(text);
    for (int i = 0; i < 5000; ++i) {
        const std::size_t at = random() % (text.size() + 1);
        switch (random() % 4) {
        case 0: {
            const std::size_t count = std::min<std::size_t>(random() % 8, text.size() - at);
            buffer.erase(at, count);
            text.erase(at, count);
            break;
        }
        case 1: {
            const std::size_t count = std::min<std::size_t>(random() % 10, text.size() - at);
            const std::string with = std::string(random() % 3, 'a') + (random() % 2 ? "\n" : "");
            buffer.replace(at, count, with);
            text.replace(at, count, with);
            break;
        }
        default: {
            const std::string piece = random() % 5 ? "x" : "a\nb\n";
            buffer.insert(at, piece);
            text.insert(at, piece);
        }
        }
    }
    CHECK(buffer.pieceCount() > 1000);
    checkLines(buffer, text);
    for (std::size_t i = 0; i < text.size(); i += 17)
        CHECK(buffer.at(i) == text[i]);
}

TEST_CASE("a paste bigger than a block gets a block of its own and is indexed")
{
    TextBuffer buffer("start\nend");
    std::string paste;
    for (int i = 0; i < 20000; ++i)
        paste += "pasted " + std::to_string(i) + "\n";
    buffer.insert(6, paste);
    std::string text = "start\n" + paste + "end";
    checkLines(buffer, text);
    buffer.insert(10, "typed");
    text.insert(10, "typed");
    CHECK(buffer.lineText(1) == "pasttypeded 0");
    CHECK(buffer.lineStart(20001) == text.size() - 3);
}

TEST_CASE("snapshots share the tree and read every line")
{
    TextBuffer buffer("a\nb\nc\n");
    const cm::TextSnapshot before = buffer.snapshot();
    buffer.replace(2, 1, "BEE");
    CHECK(before.lineText(1) == "b");
    CHECK(before.lineCount() == 4);
    CHECK(buffer.lineText(1) == "BEE");
    CHECK(buffer.version() != before.version());
}
