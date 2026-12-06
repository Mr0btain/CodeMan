#include "TerminalScreen.hpp"

#include <vterm.h>

#include <algorithm>

namespace cm {

namespace {

TermColor colorOf(const VTermColor& c, bool foreground)
{
    TermColor out;
    if (foreground ? VTERM_COLOR_IS_DEFAULT_FG(&c) : VTERM_COLOR_IS_DEFAULT_BG(&c))
        return out;
    if (VTERM_COLOR_IS_INDEXED(&c)) {
        out.kind = TermColor::Kind::Indexed;
        out.index = c.indexed.idx;
    } else {
        out.kind = TermColor::Kind::Rgb;
        out.r = c.rgb.red;
        out.g = c.rgb.green;
        out.b = c.rgb.blue;
    }
    return out;
}

VTermColor vtermColorOf(const TermColor& c, bool foreground)
{
    VTermColor out;
    switch (c.kind) {
    case TermColor::Kind::Default:
        vterm_color_rgb(&out, 0, 0, 0);
        out.type |= foreground ? VTERM_COLOR_DEFAULT_FG : VTERM_COLOR_DEFAULT_BG;
        break;
    case TermColor::Kind::Indexed: vterm_color_indexed(&out, c.index); break;
    case TermColor::Kind::Rgb: vterm_color_rgb(&out, c.r, c.g, c.b); break;
    }
    return out;
}

TermCell cellOf(const VTermScreenCell& c)
{
    TermCell out;
    if (c.chars[0] != 0xffffffffu) { // the second half of a wide character
        out.ch[0] = c.chars[0];
        out.ch[1] = c.chars[0] ? c.chars[1] : 0;
    }
    out.width = std::uint8_t(std::max<int>(0, c.width));
    if (c.chars[0] == 0xffffffffu)
        out.width = 0;
    out.attrs = std::uint8_t((c.attrs.bold ? TermCell::Bold : 0) | (c.attrs.italic ? TermCell::Italic : 0) |
                             (c.attrs.underline ? TermCell::Underline : 0) | (c.attrs.reverse ? TermCell::Reverse : 0) |
                             (c.attrs.strike ? TermCell::Strike : 0) | (c.attrs.conceal ? TermCell::Conceal : 0));
    out.fg = colorOf(c.fg, true);
    out.bg = colorOf(c.bg, false);
    return out;
}

void appendUtf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += char(c);
    } else if (c < 0x800) {
        out += char(0xC0 | (c >> 6));
        out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += char(0xE0 | (c >> 12));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xF0 | (c >> 18));
        out += char(0x80 | ((c >> 12) & 0x3F));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
}

std::string textOf(const TermLine& line)
{
    std::string out;
    for (const TermCell& cell : line.cells) {
        if (cell.width == 0)
            continue;
        if (!cell.ch[0]) {
            out += ' ';
            continue;
        }
        appendUtf8(out, cell.ch[0]);
        if (cell.ch[1])
            appendUtf8(out, cell.ch[1]);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

VTermModifier modsOf(unsigned mods)
{
    int m = VTERM_MOD_NONE;
    if (mods & TermShift)
        m |= VTERM_MOD_SHIFT;
    if (mods & TermAlt)
        m |= VTERM_MOD_ALT;
    if (mods & TermCtrl)
        m |= VTERM_MOD_CTRL;
    return VTermModifier(m);
}

} // namespace

struct TerminalCallbacks {
    static TerminalScreen& self(void* user) { return *static_cast<TerminalScreen*>(user); }

    static int damage(VTermRect, void* user)
    {
        ++self(user).version_;
        return 1;
    }
    static int moveCursor(VTermPos pos, VTermPos, int visible, void* user)
    {
        TerminalScreen& s = self(user);
        s.cursorRow_ = pos.row;
        s.cursorCol_ = pos.col;
        s.cursorVisible_ = visible != 0;
        ++s.version_;
        return 1;
    }
    static int setProp(VTermProp prop, VTermValue* value, void* user)
    {
        TerminalScreen& s = self(user);
        switch (prop) {
        case VTERM_PROP_CURSORVISIBLE: s.cursorVisible_ = value->boolean != 0; break;
        case VTERM_PROP_ALTSCREEN: s.altScreen_ = value->boolean != 0; break;
        case VTERM_PROP_MOUSE: s.mouse_ = value->number; break;
        case VTERM_PROP_TITLE:
            if (value->string.initial)
                s.titleBuilding_.clear();
            s.titleBuilding_.append(value->string.str, value->string.len);
            if (value->string.final)
                s.title_ = s.titleBuilding_;
            break;
        default: break;
        }
        ++s.version_;
        return 1;
    }
    static int bell(void* user)
    {
        if (self(user).onBell)
            self(user).onBell();
        return 1;
    }
    static int pushLine(int cols, const VTermScreenCell* cells, void* user)
    {
        self(user).pushLine(cols, cells);
        return 1;
    }
    static int popLine(int cols, VTermScreenCell* cells, void* user) { return self(user).popLine(cols, cells); }
    static int clear(void* user)
    {
        self(user).scrollback_.clear();
        ++self(user).version_;
        return 1;
    }
    static void output(const char* bytes, size_t length, void* user)
    {
        if (self(user).onOutput)
            self(user).onOutput(std::string_view(bytes, length));
    }
};

namespace {

const VTermScreenCallbacks callbacks = {
    TerminalCallbacks::damage,
    nullptr, // moverect: damage for what moved instead
    TerminalCallbacks::moveCursor,
    TerminalCallbacks::setProp,
    TerminalCallbacks::bell,
    nullptr, // resize
    TerminalCallbacks::pushLine,
    TerminalCallbacks::popLine,
    TerminalCallbacks::clear,
};

} // namespace

TerminalScreen::TerminalScreen(int rows, int cols, std::size_t scrollbackLimit)
    : rows_(std::max(1, rows)), cols_(std::max(1, cols)), limit_(scrollbackLimit)
{
    vt_ = vterm_new(rows_, cols_);
    vterm_set_utf8(vt_, 1);
    vterm_output_set_callback(vt_, TerminalCallbacks::output, this);
    screen_ = vterm_obtain_screen(vt_);
    vterm_screen_set_callbacks(screen_, &callbacks, this);
    vterm_screen_set_damage_merge(screen_, VTERM_DAMAGE_SCROLL);
    vterm_screen_enable_altscreen(screen_, 1);
    vterm_screen_enable_reflow(screen_, true);
    vterm_screen_reset(screen_, 1);
}

TerminalScreen::~TerminalScreen() { vterm_free(vt_); }

void TerminalScreen::write(std::string_view bytes)
{
    if (bytes.empty())
        return;
    vterm_input_write(vt_, bytes.data(), bytes.size());
    vterm_screen_flush_damage(screen_);
}

void TerminalScreen::resize(int rows, int cols)
{
    rows = std::max(1, rows);
    cols = std::max(1, cols);
    if (rows == rows_ && cols == cols_)
        return;
    rows_ = rows;
    cols_ = cols;
    vterm_set_size(vt_, rows, cols);
    vterm_screen_flush_damage(screen_);
    ++version_;
}

void TerminalScreen::pushLine(int cols, const void* raw)
{
    const auto* cells = static_cast<const VTermScreenCell*>(raw);
    TermLine line;
    int used = cols;
    // Trailing blanks with no color of their own aren't kept
    while (used > 0) {
        const VTermScreenCell& c = cells[used - 1];
        if (c.chars[0] != 0 || !VTERM_COLOR_IS_DEFAULT_BG(&c.bg) || c.attrs.reverse)
            break;
        --used;
    }
    line.cells.reserve(std::size_t(used));
    for (int i = 0; i < used; ++i)
        line.cells.push_back(cellOf(cells[i]));
    if (const VTermLineInfo* info = vterm_state_get_lineinfo(vterm_obtain_state(vt_), 0))
        line.continuation = info->continuation;
    scrollback_.push_back(std::move(line));
    while (scrollback_.size() > limit_)
        scrollback_.pop_front();
    ++version_;
}

int TerminalScreen::popLine(int cols, void* raw)
{
    if (scrollback_.empty())
        return 0;
    auto* cells = static_cast<VTermScreenCell*>(raw);
    const TermLine& line = scrollback_.back();
    for (int i = 0; i < cols; ++i) {
        VTermScreenCell& c = cells[i];
        c = VTermScreenCell{};
        c.width = 1;
        c.fg = vtermColorOf({}, true);
        c.bg = vtermColorOf({}, false);
        if (std::size_t(i) >= line.cells.size())
            continue;
        const TermCell& t = line.cells[std::size_t(i)];
        c.chars[0] = t.width == 0 ? 0xffffffffu : t.ch[0];
        c.chars[1] = t.width == 0 ? 0 : t.ch[1];
        c.width = char(t.width == 0 ? 1 : t.width);
        c.attrs.bold = (t.attrs & TermCell::Bold) != 0;
        c.attrs.italic = (t.attrs & TermCell::Italic) != 0;
        c.attrs.underline = (t.attrs & TermCell::Underline) ? 1 : 0;
        c.attrs.reverse = (t.attrs & TermCell::Reverse) != 0;
        c.attrs.strike = (t.attrs & TermCell::Strike) != 0;
        c.attrs.conceal = (t.attrs & TermCell::Conceal) != 0;
        c.fg = vtermColorOf(t.fg, true);
        c.bg = vtermColorOf(t.bg, false);
    }
    scrollback_.pop_back();
    ++version_;
    return 1;
}

TermLine TerminalScreen::screenLine(int row) const
{
    TermLine line;
    line.cells.reserve(std::size_t(cols_));
    VTermScreenCell cell;
    for (int col = 0; col < cols_; ++col) {
        if (vterm_screen_get_cell(screen_, VTermPos{row, col}, &cell))
            line.cells.push_back(cellOf(cell));
        else
            line.cells.emplace_back();
    }
    if (const VTermLineInfo* info = vterm_state_get_lineinfo(vterm_obtain_state(vt_), row))
        line.continuation = info->continuation;
    return line;
}

TermLine TerminalScreen::line(std::size_t index) const
{
    if (index < scrollback_.size())
        return scrollback_[index];
    const std::size_t row = index - scrollback_.size();
    return row < std::size_t(rows_) ? screenLine(int(row)) : TermLine{};
}

std::string TerminalScreen::lineText(std::size_t index) const { return textOf(line(index)); }

std::string TerminalScreen::screenText() const
{
    std::vector<std::string> lines;
    for (int row = 0; row < rows_; ++row)
        lines.push_back(textOf(screenLine(row)));
    while (!lines.empty() && lines.back().empty())
        lines.pop_back();
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i)
        out += (i ? "\n" : "") + lines[i];
    return out;
}

void TerminalScreen::key(TermKey key, unsigned mods)
{
    VTermKey k = VTERM_KEY_NONE;
    switch (key) {
    case TermKey::Enter: k = VTERM_KEY_ENTER; break;
    case TermKey::Tab: k = VTERM_KEY_TAB; break;
    case TermKey::Backspace: k = VTERM_KEY_BACKSPACE; break;
    case TermKey::Escape: k = VTERM_KEY_ESCAPE; break;
    case TermKey::Up: k = VTERM_KEY_UP; break;
    case TermKey::Down: k = VTERM_KEY_DOWN; break;
    case TermKey::Left: k = VTERM_KEY_LEFT; break;
    case TermKey::Right: k = VTERM_KEY_RIGHT; break;
    case TermKey::Insert: k = VTERM_KEY_INS; break;
    case TermKey::Delete: k = VTERM_KEY_DEL; break;
    case TermKey::Home: k = VTERM_KEY_HOME; break;
    case TermKey::End: k = VTERM_KEY_END; break;
    case TermKey::PageUp: k = VTERM_KEY_PAGEUP; break;
    case TermKey::PageDown: k = VTERM_KEY_PAGEDOWN; break;
    default: k = VTermKey(VTERM_KEY_FUNCTION(1 + int(key) - int(TermKey::F1))); break;
    }
    vterm_keyboard_key(vt_, k, modsOf(mods));
}

void TerminalScreen::character(char32_t c, unsigned mods) { vterm_keyboard_unichar(vt_, std::uint32_t(c), modsOf(mods)); }

void TerminalScreen::text(std::string_view utf8)
{
    // Decoded here so a multibyte character goes as one
    for (std::size_t i = 0; i < utf8.size();) {
        const auto b = static_cast<unsigned char>(utf8[i]);
        char32_t c = b;
        std::size_t n = 1;
        if (b >= 0xF0) {
            c = b & 0x07;
            n = 4;
        } else if (b >= 0xE0) {
            c = b & 0x0F;
            n = 3;
        } else if (b >= 0xC0) {
            c = b & 0x1F;
            n = 2;
        }
        if (i + n > utf8.size())
            break;
        for (std::size_t k = 1; k < n; ++k)
            c = (c << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
        i += n;
        if (c == '\n' || c == '\r')
            vterm_keyboard_key(vt_, VTERM_KEY_ENTER, VTERM_MOD_NONE);
        else if (c == '\t')
            vterm_keyboard_key(vt_, VTERM_KEY_TAB, VTERM_MOD_NONE);
        else
            vterm_keyboard_unichar(vt_, std::uint32_t(c), VTERM_MOD_NONE);
    }
}

std::string sanitizePaste(std::string_view utf8)
{
    // Line breaks as Enter (CR), the way a terminal sends them. Other control characters go: an ESC in copied text
    // could end the bracketed paste early ("\x1b[201~") and have the shell run what follows
    std::string text;
    text.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        if (c == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n')
            continue;
        if (c == '\n' || c == '\r') {
            text += '\r';
            continue;
        }
        if ((c < 0x20 && c != '\t') || c == 0x7f)
            continue;
        // C1 controls (U+0080 to U+009F), which some terminals read as ESC sequences
        if (c == 0xC2 && i + 1 < utf8.size() && static_cast<unsigned char>(utf8[i + 1]) >= 0x80 &&
            static_cast<unsigned char>(utf8[i + 1]) <= 0x9F) {
            ++i;
            continue;
        }
        text += char(c);
    }
    return text;
}

void TerminalScreen::paste(std::string_view utf8)
{
    vterm_keyboard_start_paste(vt_);
    std::string text = sanitizePaste(utf8);
    if (onOutput)
        onOutput(text);
    vterm_keyboard_end_paste(vt_);
}

void TerminalScreen::mouseMove(int row, int col, unsigned mods) { vterm_mouse_move(vt_, row, col, modsOf(mods)); }

void TerminalScreen::mouseButton(int button, bool pressed, unsigned mods)
{
    vterm_mouse_button(vt_, button, pressed, modsOf(mods));
}

void TerminalScreen::clearScrollback()
{
    scrollback_.clear();
    write("\x1b[H\x1b[2J");
    ++version_;
}

void xtermColor(int index, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b)
{
    if (index >= 232) {
        const int level = 8 + (index - 232) * 10;
        r = g = b = std::uint8_t(level);
        return;
    }
    if (index >= 16) {
        static const int steps[6] = {0, 95, 135, 175, 215, 255};
        const int i = index - 16;
        r = std::uint8_t(steps[(i / 36) % 6]);
        g = std::uint8_t(steps[(i / 6) % 6]);
        b = std::uint8_t(steps[i % 6]);
        return;
    }
    // The classic palette, for when there's no theme to ask
    static const std::uint8_t ansi[16][3] = {{0, 0, 0},       {205, 49, 49},   {13, 188, 121},  {229, 229, 16},
                                             {36, 114, 200},  {188, 63, 188},  {17, 168, 205},  {229, 229, 229},
                                             {102, 102, 102}, {241, 76, 76},   {35, 209, 139},  {245, 245, 67},
                                             {59, 142, 234},  {214, 112, 214}, {41, 184, 219},  {255, 255, 255}};
    const int i = std::clamp(index, 0, 15);
    r = ansi[i][0];
    g = ansi[i][1];
    b = ansi[i][2];
}

} // namespace cm
