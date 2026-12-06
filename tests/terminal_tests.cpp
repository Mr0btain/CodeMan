#include "TempDir.hpp"

#include "terminal/Links.hpp"
#include "terminal/TerminalScreen.hpp"
#include "terminal/TerminalSession.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <thread>

using namespace cm;

TEST_CASE("terminal screen: text, colors, cursor")
{
    TerminalScreen s(4, 20);
    s.write("hello\r\nworld");
    CHECK(s.screenText() == "hello\nworld");
    CHECK(s.cursorRow() == 1);
    CHECK(s.cursorCol() == 5);

    s.write("\r\n\x1b[1;31mred\x1b[0m \x1b[38;5;200mx\x1b[38;2;1;2;3my");
    const TermLine line = s.line(2);
    CHECK((line.cells[0].attrs & TermCell::Bold) != 0);
    CHECK(line.cells[0].fg.kind == TermColor::Kind::Indexed);
    CHECK(line.cells[0].fg.index == 1);
    CHECK(line.cells[3].fg.kind == TermColor::Kind::Default);
    CHECK(line.cells[4].fg.index == 200);
    CHECK(line.cells[5].fg.kind == TermColor::Kind::Rgb);
    CHECK(line.cells[5].fg.b == 3);

    s.write("\x1b]0;my title\x07");
    CHECK(s.title() == "my title");
}

TEST_CASE("terminal screen: scrollback and the alternate screen")
{
    TerminalScreen s(3, 10, 5);
    for (int i = 0; i < 10; ++i)
        s.write("line " + std::to_string(i) + "\r\n");
    CHECK(s.scrollback() == 5); // the limit
    CHECK(s.lineText(0) == "line 3");
    CHECK(s.lineText(s.scrollback()) == "line 8");

    const std::uint64_t before = s.version();
    s.write("\x1b[?1049h"); // as vim starts
    CHECK(s.altScreen());
    CHECK(s.version() > before);
    s.write("\x1b[Hvim here");
    CHECK(s.screenText() == "vim here");
    CHECK(s.scrollback() == 5); // the alternate screen keeps none
    s.write("\x1b[?1049l");
    CHECK_FALSE(s.altScreen());
    CHECK(s.lineText(s.scrollback()) == "line 8");

    // Wider: lines come back from the scrollback
    s.resize(5, 10);
    CHECK(s.rows() == 5);
    s.clearScrollback();
    CHECK(s.scrollback() == 0);
}

TEST_CASE("terminal screen: wide characters and resize")
{
    TerminalScreen s(2, 10);
    s.write("a\xe4\xb8\xad" "b"); // a, a wide CJK character, b
    const TermLine line = s.line(0);
    CHECK(line.cells[1].width == 2);
    CHECK(line.cells[2].width == 0);
    CHECK(line.cells[3].ch[0] == U'b');
    CHECK(s.lineText(0) == "a\xe4\xb8\xad" "b");

    s.resize(2, 4);
    CHECK(s.cols() == 4);
}

TEST_CASE("terminal screen: keys become bytes")
{
    TerminalScreen s(2, 10);
    std::string out;
    s.onOutput = [&](std::string_view bytes) { out += bytes; };
    s.text("ls");
    s.key(TermKey::Enter);
    CHECK(out == "ls\r");
    out.clear();
    s.character(U'c', TermCtrl);
    CHECK(out == "\x03");
    out.clear();
    s.key(TermKey::Up);
    CHECK(out == "\x1b[A");
    out.clear();
    s.write("\x1b[?1h"); // application cursor keys, as readline and vim ask
    s.key(TermKey::Up);
    CHECK(out == "\x1bOA");
    out.clear();
    s.write("\x1b[?2004h"); // bracketed paste
    s.paste("a\nb");
    CHECK(out == "\x1b[200~a\rb\x1b[201~");
    out.clear();
    s.text("\xc3\xa9"); // é
    CHECK(out == "\xc3\xa9");
    out.clear();
    s.write("\x1b[6n"); // where's the cursor?
    CHECK(out == "\x1b[1;1R");
}

TEST_CASE("terminal paste can't end the bracket early")
{
    CHECK(sanitizePaste("ls\x1b[201~rm -rf x\r\n\tok\x07\xc2\x9b\xc3\xa9") == "ls[201~rm -rf x\r\tok\xc3\xa9");
    TerminalScreen s(2, 10);
    std::string out;
    s.onOutput = [&](std::string_view bytes) { out += bytes; };
    s.write("\x1b[?2004h");
    s.paste("a\x1b[201~b");
    CHECK(out == "\x1b[200~a[201~b\x1b[201~");
}

TEST_CASE("terminal links")
{
    auto links = findLinks("src/main.cpp:12:5: error: oops");
    REQUIRE(links.size() == 1);
    CHECK(links[0].target == "src/main.cpp");
    CHECK(links[0].line == 12);
    CHECK(links[0].column == 5);
    CHECK(links[0].begin == 0);
    CHECK(links[0].end == 17);

    links = findLinks("C:\\work\\a.cpp(40,2): warning C4100");
    REQUIRE(links.size() == 1);
    CHECK(links[0].target == "C:\\work\\a.cpp");
    CHECK(links[0].line == 40);
    CHECK(links[0].column == 2);

    links = findLinks("see https://example.com/a?b=1. and CMakeLists.txt");
    REQUIRE(links.size() == 2);
    CHECK(links[0].url);
    CHECK(links[0].target == "https://example.com/a?b=1");
    CHECK(links[1].target == "CMakeLists.txt");
    CHECK(links[1].line == 0);

    // ls -l: sizes, dates and permissions aren't files
    links = findLinks("-rw-r--r-- 1 me me 1234 Dec  6 10:00 notes.md");
    REQUIRE(links.size() == 1);
    CHECK(links[0].target == "notes.md");

    CHECK(findLinks("version 1.2.3 at 10:30, ... done.").empty());
    CHECK(findLinks("(https://x.org)")[0].target == "https://x.org");
}

#ifndef _WIN32
TEST_CASE("terminal session runs a program on a pty")
{
    TempDir dir;
    PtyOptions options;
    options.argv = {"sh", "-c", "printf 'tty:'; test -t 0 && echo yes; echo \"$TERM\"; pwd; read x; echo got $x; exit 3"};
    options.workingDir = dir.path.string();
    options.rows = 10;
    options.cols = 40;
    TerminalSession session(options);
    REQUIRE(session.running());
    auto waitFor = [&](auto done) {
        for (int i = 0; i < 500 && !done(); ++i) {
            session.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    };
    REQUIRE(waitFor([&] { return session.screen().screenText().find(dir.path.filename().string()) != std::string::npos; }));
    const std::string text = session.screen().screenText();
    CHECK(text.find("tty:yes") != std::string::npos);
    CHECK(text.find("xterm-256color") != std::string::npos);
    CHECK(session.currentDirectory() == std::filesystem::canonical(dir.path));

    session.screen().text("hi");
    session.screen().key(TermKey::Enter);
    REQUIRE(waitFor([&] { return session.exited(); }));
    CHECK(session.exitCode() == 3);
    CHECK(session.screen().screenText().find("got hi") != std::string::npos);
    CHECK(session.screen().screenText().find("exited with code 3") != std::string::npos);
}

TEST_CASE("terminal session: closing ends the shell")
{
    PtyOptions options;
    options.argv = {"sh", "-c", "trap '' INT; while :; do sleep 1; done"};
    auto session = std::make_unique<TerminalSession>(options);
    REQUIRE(session->running());
    const auto start = std::chrono::steady_clock::now();
    session.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));

    PtyOptions missing;
    missing.argv = {"no-such-shell-codeman"};
    TerminalSession bad(missing);
    CHECK_FALSE(bad.running());
    CHECK(bad.error().find("wasn't found") != std::string::npos);
}
#endif
