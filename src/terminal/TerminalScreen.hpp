#pragma once

// What a terminal shows, apart from drawing it: libvterm reads what the program writes (text, colors, cursor moves,
// the alternate screen of full-screen programs) into a grid of cells, and lines that scroll off the top go into a
// scrollback of up to [scrollbackLimit] lines. Keys and pasted text become the bytes a program expects
// (onOutput). Not thread safe: one thread feeds it and reads it.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct VTerm;
struct VTermScreen;

namespace cm {

struct TermColor {
    enum class Kind : std::uint8_t { Default, Indexed, Rgb };
    Kind kind = Kind::Default;
    /** 0-15 the theme's ANSI colors, 16-255 xterm's cube and grays */
    std::uint8_t index = 0;
    std::uint8_t r = 0, g = 0, b = 0;
    bool operator==(const TermColor&) const = default;
};

struct TermCell {
    enum : std::uint8_t { Bold = 1, Italic = 2, Underline = 4, Reverse = 8, Strike = 16, Conceal = 32, Faint = 64 };
    /** 0 for an empty cell; the second is a combining mark, if any */
    char32_t ch[2] = {0, 0};
    /** 2 for a wide (CJK) character; the cell after one has width 0 */
    std::uint8_t width = 1;
    std::uint8_t attrs = 0;
    TermColor fg, bg;
    bool operator==(const TermCell&) const = default;
};

struct TermLine {
    std::vector<TermCell> cells;
    /** It's the rest of the line before it, wrapped */
    bool continuation = false;
};

/** Keys apart from text */
enum class TermKey {
    Enter, Tab, Backspace, Escape, Up, Down, Left, Right, Insert, Delete, Home, End, PageUp, PageDown,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12
};

enum TermMods : unsigned { TermShift = 1, TermAlt = 2, TermCtrl = 4 };

class TerminalScreen {
public:
    TerminalScreen(int rows, int cols, std::size_t scrollbackLimit = 10000);
    ~TerminalScreen();
    TerminalScreen(const TerminalScreen&) = delete;
    TerminalScreen& operator=(const TerminalScreen&) = delete;

    /** What the program wrote */
    void write(std::string_view bytes);
    void resize(int rows, int cols);

    int rows() const { return rows_; }
    int cols() const { return cols_; }
    std::size_t scrollback() const { return scrollback_.size(); }
    /** Scrollback then screen */
    std::size_t lineCount() const { return scrollback_.size() + std::size_t(rows_); }
    /** Line [index] of lineCount(): the scrollback's oldest is 0, the screen's top is scrollback() */
    TermLine line(std::size_t index) const;
    /** The line's text, with trailing blanks taken off */
    std::string lineText(std::size_t index) const;
    /** Rows of the screen, top to bottom, joined by newlines (trailing blank lines left out): for tests */
    std::string screenText() const;

    /** On the screen (0-based) */
    int cursorRow() const { return cursorRow_; }
    int cursorCol() const { return cursorCol_; }
    bool cursorVisible() const { return cursorVisible_; }
    /** A full-screen program (vim, less, htop) is showing: there's no scrollback to scroll through */
    bool altScreen() const { return altScreen_; }
    /** The program wants mouse events (VTERM_PROP_MOUSE != none) */
    bool mouseReporting() const { return mouse_ != 0; }
    /** The title the program set (OSC 0 or 2), empty if none */
    const std::string& title() const { return title_; }
    /** Grows when anything shown changes */
    std::uint64_t version() const { return version_; }

    void key(TermKey key, unsigned mods = 0);
    /** A typed character, with Ctrl or Alt (Ctrl+C is a character 'c' with TermCtrl) */
    void character(char32_t c, unsigned mods = 0);
    /** Typed text (UTF-8) */
    void text(std::string_view utf8);
    /** Pasted text: bracketed, when the program asked for that, so a shell doesn't run it line by line */
    void paste(std::string_view utf8);
    /** The mouse, in cells of the screen; [button] 1 left, 2 middle, 3 right, 4/5 wheel up/down */
    void mouseMove(int row, int col, unsigned mods = 0);
    void mouseButton(int button, bool pressed, unsigned mods = 0);

    /** Bytes for the program: keys, and answers to the queries programs make (cursor position, device) */
    std::function<void(std::string_view)> onOutput;
    std::function<void()> onBell;

    /** Clears the scrollback (and the screen, as the "clear" command) */
    void clearScrollback();

private:
    friend struct TerminalCallbacks;

    TermLine screenLine(int row) const;
    void pushLine(int cols, const void* cells);
    int popLine(int cols, void* cells);

    VTerm* vt_ = nullptr;
    VTermScreen* screen_ = nullptr;
    int rows_, cols_;
    std::size_t limit_;
    std::deque<TermLine> scrollback_;
    int cursorRow_ = 0, cursorCol_ = 0;
    bool cursorVisible_ = true;
    bool altScreen_ = false;
    int mouse_ = 0;
    std::string title_;
    std::string titleBuilding_;
    std::uint64_t version_ = 0;
};

/** Pasted text as it's sent: line breaks as CR, other control characters (ESC, C1) taken out */
std::string sanitizePaste(std::string_view utf8);

/** The color of xterm's 256-color index [index] (16 and up; 0-15 are the theme's) */
void xtermColor(int index, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b);

} // namespace cm
