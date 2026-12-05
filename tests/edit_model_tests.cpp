#include "editor/EditModel.hpp"

#include <doctest/doctest.h>

#include <string>

using cm::EditModel;
using cm::Selection;

namespace {

/** Text with carets marked "|" and selections "[...]" (anchor at "[", caret at "]"); "<...>" selects backwards */
EditModel make(std::string marked, std::string language = "C++")
{
    EditModel model;
    model.language = cm::languageConfigFor(language);
    std::string text;
    std::vector<Selection> selections;
    std::size_t open = 0;
    for (char c : marked) {
        if (c == '|')
            selections.push_back(Selection::at(text.size()));
        else if (c == '[' || c == '<')
            open = text.size();
        else if (c == ']')
            selections.push_back(Selection::range(open, text.size()));
        else if (c == '>')
            selections.push_back(Selection::range(text.size(), open));
        else
            text += c;
    }
    model.setText(text);
    model.setSelections(selections, selections.size() - 1);
    return model;
}

std::string show(const EditModel& model)
{
    const std::string text = model.buffer().text();
    std::string out;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        for (const Selection& s : model.selections()) {
            if (s.empty() && s.caret == i)
                out += '|';
            else if (!s.empty() && s.to() == i)
                out += s.caret > s.anchor ? ']' : '>';
        }
        for (const Selection& s : model.selections())
            if (!s.empty() && s.from() == i)
                out += s.caret > s.anchor ? '[' : '<';
        if (i < text.size())
            out += text[i];
    }
    return out;
}

} // namespace

TEST_CASE("typing at several carets, and one undo step for it")
{
    EditModel m = make("a|b\nc|d");
    m.type("x");
    m.type("y");
    CHECK(show(m) == "axy|b\ncxy|d");
    m.undo();
    CHECK(show(m) == "a|b\nc|d");
    m.redo();
    CHECK(show(m) == "axy|b\ncxy|d");
}

TEST_CASE("a caret move ends the typing undo step")
{
    EditModel m = make("|");
    m.type("a");
    m.moveHorizontally(-1, false, false);
    m.moveHorizontally(1, false, false);
    m.type("b");
    m.undo();
    CHECK(show(m) == "a|");
}

TEST_CASE("the state id comes back with undo, so undoing to the saved text isn't modified")
{
    EditModel m = make("|");
    const auto saved = m.stateId();
    m.type("a");
    CHECK(m.stateId() != saved);
    m.undo();
    CHECK(m.stateId() == saved);
}

TEST_CASE("brackets and quotes pair up, are typed over and deleted together")
{
    EditModel m = make("f|");
    m.type("(");
    CHECK(show(m) == "f(|)");
    m.type("\"");
    CHECK(show(m) == "f(\"|\")");
    m.type("\"");
    CHECK(show(m) == "f(\"\"|)");
    m.type(")");
    CHECK(show(m) == "f(\"\")|");

    EditModel b = make("x = (|)");
    b.backspace(false);
    CHECK(show(b) == "x = |");

    EditModel word = make("don|");
    word.type("'");
    CHECK(show(word) == "don'|");

    EditModel wrap = make("[abc]");
    wrap.type("(");
    CHECK(show(wrap) == "([abc])");
}

TEST_CASE("Enter keeps indentation and opens a block")
{
    EditModel m = make("    if (x) {|}");
    m.enter();
    CHECK(show(m) == "    if (x) {\n        |\n    }");

    EditModel plain = make("    int a;|");
    plain.enter();
    CHECK(show(plain) == "    int a;\n    |");

    EditModel crlf = make("  a|");
    crlf.newline = "\r\n";
    crlf.enter();
    CHECK(crlf.buffer().text() == "  a\r\n  ");

    EditModel closing = make("{\n    |");
    closing.type("}");
    CHECK(show(closing) == "{\n}|");
}

TEST_CASE("backspace in indentation goes back a tab stop")
{
    EditModel m = make("        |x");
    m.backspace(false);
    CHECK(show(m) == "    |x");
    EditModel odd = make("      |x");
    odd.backspace(false);
    CHECK(show(odd) == "    |x");
}

TEST_CASE("Tab and Shift+Tab indent selected lines")
{
    EditModel m = make("[a\nb]\nc");
    m.tab();
    CHECK(m.buffer().text() == "    a\n    b\nc");
    m.unindent();
    CHECK(m.buffer().text() == "a\nb\nc");

    EditModel caret = make("ab|");
    caret.tab();
    CHECK(show(caret) == "ab  |");
}

TEST_CASE("word moves and deletes")
{
    EditModel m = make("foo.bar  baz|");
    m.moveHorizontally(-1, true, false);
    CHECK(show(m) == "foo.bar  |baz");
    m.moveHorizontally(-1, true, false);
    CHECK(show(m) == "foo.|bar  baz");
    m.backspace(true);
    CHECK(show(m) == "foo|bar  baz");
    m.deleteForward(true);
    CHECK(show(m) == "foo|  baz");
}

TEST_CASE("Home goes to the first non-blank, then the line start")
{
    EditModel m = make("   ab|c");
    m.moveToLineEdge(false, false);
    CHECK(show(m) == "   |abc");
    m.moveToLineEdge(false, false);
    CHECK(show(m) == "|   abc");
    m.moveToLineEdge(true, true);
    CHECK(show(m) == "[   abc]");
}

TEST_CASE("vertical moves keep their column over short lines")
{
    EditModel m = make("abcd|\nx\nabcdef");
    m.moveVertically(1, false);
    CHECK(show(m) == "abcd\nx|\nabcdef");
    m.moveVertically(1, false);
    CHECK(show(m) == "abcd\nx\nabcd|ef");
}

TEST_CASE("carets added above and below, and Escape")
{
    EditModel m = make("abc\nab|c\nabc");
    m.addCaretVertically(1);
    m.addCaretVertically(-1);
    CHECK(show(m) == "ab|c\nab|c\nab|c");
    m.collapse();
    CHECK(m.selections().size() == 1);
}

TEST_CASE("select next occurrence, all occurrences, and unselect")
{
    EditModel m = make("foo bar fo|o foo");
    CHECK(m.selectNextOccurrence());
    CHECK(show(m) == "foo bar [foo] foo");
    CHECK(m.selectNextOccurrence());
    CHECK(show(m) == "foo bar [foo] [foo]");
    CHECK(m.selectNextOccurrence());
    CHECK(show(m) == "[foo] bar [foo] [foo]");
    CHECK(!m.selectNextOccurrence());
    m.unselectOccurrence();
    CHECK(m.selections().size() == 2);

    EditModel all = make("ab x ab|");
    all.selectAllOccurrences();
    CHECK(show(all) == "[ab] x [ab]");
    all.type("cd");
    CHECK(show(all) == "cd| x cd|");
}

TEST_CASE("extend selection grows through word, brackets and lines, and shrinks back")
{
    EditModel m = make("f(a, b|cd)\nx");
    m.extendSelection();
    CHECK(show(m) == "f(a, [bcd])\nx");
    m.extendSelection();
    CHECK(show(m) == "f([a, bcd])\nx");
    m.extendSelection();
    CHECK(show(m) == "f[(a, bcd)]\nx");
    m.extendSelection();
    CHECK(show(m) == "[f(a, bcd)]\nx");
    m.shrinkSelection();
    m.shrinkSelection();
    CHECK(show(m) == "f([a, bcd])\nx");
}

TEST_CASE("duplicate, delete and move lines")
{
    EditModel d = make("ab|\ncd");
    d.duplicate();
    CHECK(show(d) == "ab\nab|\ncd");
    EditModel ds = make("a[bc]d");
    ds.duplicate();
    CHECK(show(ds) == "abc[bc]d");

    EditModel del = make("one\ntw|o\nthree");
    del.deleteLines();
    CHECK(show(del) == "one\nth|ree");
    EditModel last = make("one\nt|wo");
    last.deleteLines();
    CHECK(show(last) == "o|ne");

    EditModel up = make("one\ntw|o\nthree");
    up.moveLines(-1);
    CHECK(show(up) == "tw|o\none\nthree");
    up.moveLines(1);
    up.moveLines(1);
    CHECK(show(up) == "one\nthree\ntw|o");
    up.moveLines(1); // already last
    CHECK(show(up) == "one\nthree\ntw|o");
}

TEST_CASE("join lines")
{
    EditModel m = make("a|  \n    b\nc");
    m.joinLines();
    CHECK(show(m) == "a| b\nc");
}

TEST_CASE("line and block comments toggle")
{
    EditModel m = make("[  a\n    b]\n");
    m.toggleLineComment();
    CHECK(m.buffer().text() == "  // a\n  //   b\n");
    m.toggleLineComment();
    CHECK(m.buffer().text() == "  a\n    b\n");

    EditModel single = make("x|\ny");
    single.toggleLineComment();
    CHECK(show(single) == "// x\ny|");

    EditModel cmake = make("set(A 1)|", "CMake");
    cmake.toggleLineComment();
    CHECK(cmake.buffer().text() == "# set(A 1)");

    EditModel block = make("a [b] c");
    block.toggleBlockComment();
    CHECK(block.buffer().text() == "a /*b*/ c");
    block.toggleBlockComment();
    CHECK(block.buffer().text() == "a b c");
}

TEST_CASE("toggle case, copy and paste whole lines")
{
    EditModel m = make("[abC]");
    m.toggleCase();
    CHECK(show(m) == "[ABC]");
    m.toggleCase();
    CHECK(show(m) == "[abc]");

    EditModel c = make("one\ntw|o");
    bool whole = false;
    const std::string copied = c.copyText(whole);
    CHECK(whole);
    CHECK(copied == "two\n");
    c.setCaret(1);
    c.paste(copied, whole);
    CHECK(show(c) == "two\no|ne\ntwo");

    EditModel multi = make("|\n|");
    multi.paste("a\nb", false);
    CHECK(show(multi) == "a|\nb|");
}

TEST_CASE("matching brackets")
{
    EditModel m = make("f(a(1), {b})|");
    const auto pair = m.bracketPair(m.primary().caret);
    REQUIRE(pair);
    CHECK(pair->first == 1);
    CHECK(pair->second == 11);
    CHECK(m.bracketPair(3) == std::pair<std::size_t, std::size_t>{3, 5});
}

TEST_CASE("read-only models refuse edits")
{
    EditModel m = make("ab|");
    m.readOnly = true;
    m.type("x");
    m.backspace(false);
    CHECK(m.buffer().text() == "ab");
}
