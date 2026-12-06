#include "TerminalElement.hpp"

#include "terminal/TerminalSession.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/TextInputContext.h>
#include <RmlUi/Core/TextInputHandler.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace cm {

namespace {

/** A color as RmlUi draws it, field by field (see EditorElement's premultiplied) */
Paint paintOf(std::uint8_t r, std::uint8_t g, std::uint8_t b, float alpha = 1.f)
{
    Paint paint;
    paint.red = Rml::byte(std::lround(float(r) * alpha));
    paint.green = Rml::byte(std::lround(float(g) * alpha));
    paint.blue = Rml::byte(std::lround(float(b) * alpha));
    paint.alpha = Rml::byte(std::lround(255.f * alpha));
    return paint;
}

Paint paintOf(tmui::Color c, float alpha = 1.f) { return paintOf(c.r, c.g, c.b, alpha * float(c.a) / 255.f); }

tmui::Color mix(tmui::Color a, tmui::Color b, float t)
{
    auto m = [t](std::uint8_t x, std::uint8_t y) { return std::uint8_t(std::lround(float(x) + (float(y) - float(x)) * t)); };
    tmui::Color out;
    out.r = m(a.r, b.r);
    out.g = m(a.g, b.g);
    out.b = m(a.b, b.b);
    return out;
}

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::uint64_t hashOf(const TermLine& line)
{
    std::uint64_t h = 1469598103934665603ull;
    auto add = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (const TermCell& c : line.cells) {
        add(c.ch[0]);
        add(c.ch[1]);
        add(c.width | (unsigned(c.attrs) << 8) | (unsigned(c.fg.kind) << 16) | (unsigned(c.fg.index) << 24));
        add(c.fg.r | (unsigned(c.fg.g) << 8) | (unsigned(c.fg.b) << 16));
        // The background matters to the glyphs only through reverse video and concealed text
        if (c.attrs & (TermCell::Reverse | TermCell::Conceal))
            add(unsigned(c.bg.kind) | (unsigned(c.bg.index) << 8) | (unsigned(c.bg.r) << 16) | (std::uint64_t(c.bg.g) << 24) |
                (std::uint64_t(c.bg.b) << 32));
    }
    return h;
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

/** The text of [line] and, for each byte, the column it's in */
std::string textWithColumns(const TermLine& line, std::vector<int>& columns)
{
    std::string text;
    columns.clear();
    for (std::size_t col = 0; col < line.cells.size(); ++col) {
        const TermCell& c = line.cells[col];
        if (c.width == 0)
            continue;
        const std::size_t before = text.size();
        if (!c.ch[0])
            text += ' ';
        else {
            appendUtf8(text, c.ch[0]);
            if (c.ch[1])
                appendUtf8(text, c.ch[1]);
        }
        columns.insert(columns.end(), text.size() - before, int(col));
    }
    return text;
}

bool wordChar(char32_t c)
{
    return c > 0x7f || std::isalnum(int(c)) || std::u32string_view(U"_-./~:@+%").find(c) != std::u32string_view::npos;
}

} // namespace

/** Where an IME shows its candidates: the cursor's cell */
class TerminalInputContext final : public Rml::TextInputContext {
public:
    explicit TerminalInputContext(TerminalElement& terminal) : terminal_(terminal) {}
    bool GetBoundingBox(Rml::Rectanglef& out) const override
    {
        const Rml::Vector2f origin = terminal_.GetAbsoluteOffset(Rml::BoxArea::Content);
        const TerminalScreen* screen = terminal_.session_ ? &terminal_.session_->screen() : nullptr;
        const float x = origin.x + float(screen ? screen->cursorCol() : 0) * terminal_.cellWidth_;
        const float y = origin.y + float(screen ? screen->cursorRow() : 0) * terminal_.lineHeight_;
        out = Rml::Rectanglef::FromPositionSize({x, y}, {1.f, terminal_.lineHeight_});
        return true;
    }
    void GetSelectionRange(int& start, int& end) const override { start = end = 0; }
    void SetSelectionRange(int, int) override {}
    void SetCursorPosition(int) override {}
    void SetText(Rml::StringView, int, int) override {}
    void SetCompositionRange(int, int) override {}
    void CommitComposition(Rml::StringView) override {}

private:
    TerminalElement& terminal_;
};

RMLUI_RTTI_Define(TerminalElement)

void TerminalElement::registerElement()
{
    static Rml::ElementInstancerGeneric<TerminalElement> instancer;
    Rml::Factory::RegisterElementInstancer("cm-terminal", &instancer);
}

namespace {
constexpr Rml::EventId listenedEvents[] = {Rml::EventId::Keydown,   Rml::EventId::Textinput, Rml::EventId::Mousedown,
                                           Rml::EventId::Drag,      Rml::EventId::Mouseup,   Rml::EventId::Mousemove,
                                           Rml::EventId::Mouseout,  Rml::EventId::Mousescroll, Rml::EventId::Focus,
                                           Rml::EventId::Blur};
}

TerminalElement::TerminalElement(const Rml::String& tag) : Rml::Element(tag)
{
    for (Rml::EventId id : listenedEvents)
        AddEventListener(id, this);
    setColors(tmui::Colors{});
}

TerminalElement::~TerminalElement()
{
    for (Rml::EventId id : listenedEvents)
        RemoveEventListener(id, this);
    if (inputContext_)
        if (Rml::Context* context = GetContext())
            if (Rml::TextInputHandler* handler = context->GetTextInputHandler())
                handler->OnDestroy(inputContext_.get());
}

void TerminalElement::setSession(TerminalSession* session)
{
    if (session == session_)
        return;
    session_ = session;
    scroll_ = 0;
    seenScrollback_ = session ? session->screen().scrollback() : 0;
    seenVersion_ = ~0ull;
    hasSelection_ = false;
    hover_.reset();
    linkCache_.clear();
    fit();
}

void TerminalElement::setColors(const tmui::Colors& colors)
{
    colors_ = colors;
    // The theme's tones for the eight ANSI colors; the bright eight lean toward the text color
    const tmui::Color black = colors.isDark ? mix(colors.background, colors.text, 0.15f) : mix(colors.text, colors.background, 0.1f);
    const tmui::Color white = colors.isDark ? colors.textMuted : mix(colors.textMuted, colors.background, 0.3f);
    const tmui::Color base[8] = {black,
                                 colors.danger.color,
                                 colors.success.color,
                                 colors.warning.color,
                                 colors.accent.color,
                                 mix(colors.danger.color, colors.accent.color, 0.5f),
                                 mix(colors.accent.color, colors.success.color, 0.5f),
                                 white};
    for (int i = 0; i < 8; ++i) {
        ansi_[i] = paintOf(base[i]);
        ansi_[i + 8] = paintOf(i == 0 ? colors.textFaint : i == 7 ? colors.text : mix(base[i], colors.text, colors.isDark ? 0.3f : 0.0f));
    }
    rowCache_.clear();
}

// --- Layout ---

bool TerminalElement::updateMetrics()
{
    const Rml::FontFaceHandle font = GetFontFaceHandle();
    if (!font)
        return false;
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    const int version = engine->GetVersion(font);
    if (font == font_ && version == fontVersion_)
        return true;
    font_ = font;
    fontVersion_ = version;
    effects_ = engine->PrepareFontEffects(font, Rml::FontEffectList{});
    // Bold is drawn in the regular face, brighter: a bold face asked for by weight may not be the same family's
    bold_ = font;
    boldEffects_ = effects_;
    static const Rml::String language;
    const Rml::TextShapingContext shaping{language};
    cellWidth_ = std::max(1.f, float(engine->GetStringWidth(font, Rml::String(100, 'M'), shaping)) / 100.f);
    const Rml::FontMetrics& metrics = engine->GetFontMetrics(font);
    lineHeight_ = std::max(1.f, std::round(std::max(GetLineHeight(), metrics.ascent + metrics.descent)));
    baseline_ = std::round((lineHeight_ - (metrics.ascent + metrics.descent)) / 2 + metrics.ascent);
    rowCache_.clear();
    return true;
}

int TerminalElement::fitRows() { return std::max(2, int(std::floor(GetClientHeight() / lineHeight_))); }

int TerminalElement::fitCols()
{
    const float bar = std::round(8.f * GetContext()->GetDensityIndependentPixelRatio());
    return std::max(10, int(std::floor((GetClientWidth() - bar) / cellWidth_)));
}

void TerminalElement::fit()
{
    if (!session_ || !GetContext() || GetClientWidth() <= 0 || GetClientHeight() <= 0 || !updateMetrics())
        return;
    session_->resize(fitRows(), fitCols());
}

void TerminalElement::OnResize() { fit(); }

std::size_t TerminalElement::topLine() const
{
    const TerminalScreen& s = session_->screen();
    return s.scrollback() - std::min(scroll_, s.scrollback());
}

TerminalElement::Pos TerminalElement::cellAt(Rml::Vector2f absolute, bool clampToScreen)
{
    const Rml::Vector2f origin = GetAbsoluteOffset(Rml::BoxArea::Content);
    const TerminalScreen& s = session_->screen();
    float row = std::floor((absolute.y - origin.y) / lineHeight_);
    if (clampToScreen)
        row = std::clamp(row, 0.f, float(s.rows() - 1));
    const long line = long(topLine()) + long(row);
    Pos pos;
    pos.line = std::size_t(std::clamp(line, 0l, long(s.lineCount()) - 1));
    pos.col = std::clamp(int(std::lround((absolute.x - origin.x) / cellWidth_ - 0.25f)), 0, s.cols());
    return pos;
}

Rml::Vector2f TerminalElement::cellCentre(int row, int col)
{
    const Rml::Vector2f origin = GetAbsoluteOffset(Rml::BoxArea::Content);
    return {origin.x + (float(col) + 0.5f) * cellWidth_, origin.y + (float(row) + 0.5f) * lineHeight_};
}

void TerminalElement::scrollToBottom() { scroll_ = 0; }

void TerminalElement::typed()
{
    scroll_ = 0;
    hasSelection_ = false;
}

// --- Selection and the clipboard ---

std::string TerminalElement::selectedText() const
{
    if (!session_ || !hasSelection_ || anchor_ == head_)
        return {};
    const TerminalScreen& s = session_->screen();
    const Pos from = std::min(anchor_, head_), to = std::max(anchor_, head_);
    std::string out;
    for (std::size_t line = from.line; line <= to.line && line < s.lineCount(); ++line) {
        const TermLine l = s.line(line);
        const int a = line == from.line ? from.col : 0;
        const int z = line == to.line ? to.col : int(l.cells.size());
        std::string text;
        for (int col = a; col < z && col < int(l.cells.size()); ++col) {
            const TermCell& c = l.cells[std::size_t(col)];
            if (c.width == 0)
                continue;
            if (!c.ch[0])
                text += ' ';
            else {
                appendUtf8(text, c.ch[0]);
                if (c.ch[1])
                    appendUtf8(text, c.ch[1]);
            }
        }
        if (line != to.line || z >= int(l.cells.size()))
            while (!text.empty() && text.back() == ' ')
                text.pop_back();
        out += text;
        // A wrapped line goes on without a break
        if (line != to.line && !(line + 1 < s.lineCount() && s.line(line + 1).continuation))
            out += '\n';
    }
    return out;
}

void TerminalElement::selectAll()
{
    if (!session_)
        return;
    const TerminalScreen& s = session_->screen();
    anchor_ = {0, 0};
    head_ = {s.lineCount() - 1, s.cols()};
    hasSelection_ = true;
}

void TerminalElement::clearSelection() { hasSelection_ = false; }

void TerminalElement::copy()
{
    const std::string text = selectedText();
    if (!text.empty())
        Rml::GetSystemInterface()->SetClipboardText(text);
}

void TerminalElement::paste()
{
    if (!session_ || !session_->running())
        return;
    Rml::String text;
    Rml::GetSystemInterface()->GetClipboardText(text);
    if (text.empty())
        return;
    typed();
    session_->screen().paste(text);
}

void TerminalElement::selectWord(Pos pos)
{
    const TermLine line = session_->screen().line(pos.line);
    auto at = [&](int col) { return col >= 0 && col < int(line.cells.size()) ? line.cells[std::size_t(col)].ch[0] : char32_t(0); };
    if (!wordChar(at(pos.col))) {
        anchor_ = pos;
        head_ = {pos.line, pos.col + 1};
        return;
    }
    int a = pos.col, z = pos.col;
    while (a > 0 && wordChar(at(a - 1)))
        --a;
    while (z < int(line.cells.size()) && wordChar(at(z)))
        ++z;
    anchor_ = {pos.line, a};
    head_ = {pos.line, z};
}

// --- Links ---

std::optional<TextLink> TerminalElement::linkAt(Pos pos)
{
    if (!session_)
        return std::nullopt;
    std::vector<int> columns;
    const std::string text = textWithColumns(session_->screen().line(pos.line), columns);
    for (TextLink& link : findLinks(text)) {
        if (link.begin >= columns.size())
            continue;
        const int a = columns[link.begin];
        const int z = link.end > 0 && link.end - 1 < columns.size() ? columns[link.end - 1] + 1 : int(columns.size());
        if (pos.col < a || pos.col >= z)
            continue;
        if (!link.url) {
            const std::string key = link.target;
            auto it = linkCache_.find(key);
            if (it == linkCache_.end())
                it = linkCache_.emplace(key, isLink ? isLink(link) : false).first;
            if (!it->second)
                return std::nullopt;
        }
        // Columns, from here on
        link.begin = std::size_t(a);
        link.end = std::size_t(z);
        return link;
    }
    return std::nullopt;
}

// --- Input ---

void TerminalElement::ProcessEvent(Rml::Event& event)
{
    switch (event.GetId()) {
    case Rml::EventId::Keydown:
        if (onKey(event))
            event.StopPropagation();
        break;
    case Rml::EventId::Textinput: {
        const Rml::String text = event.GetParameter<Rml::String>("text", "");
        event.StopPropagation();
        // RmlUi sends Enter as text too, after the key; it went as a key already
        if (text == "\n" || text == "\r" || text == "\t")
            break;
        if (session_ && session_->running() && !text.empty()) {
            typed();
            session_->screen().text(text);
        }
        break;
    }
    case Rml::EventId::Mousedown:
    case Rml::EventId::Drag:
    case Rml::EventId::Mouseup:
    case Rml::EventId::Mousemove:
    case Rml::EventId::Mouseout: onMouse(event); break;
    case Rml::EventId::Mousescroll: {
        if (!session_)
            break;
        const float dy = event.GetParameter<float>("wheel_delta_y", 0.f);
        if (dy == 0)
            break;
        TerminalScreen& s = session_->screen();
        const int steps = std::max(1, int(std::lround(std::abs(dy) * 3)));
        if (s.mouseReporting() && !event.GetParameter<int>("shift_key", 0)) {
            const Pos pos = cellAt({event.GetParameter<float>("mouse_x", 0), event.GetParameter<float>("mouse_y", 0)});
            s.mouseMove(int(pos.line - s.scrollback()), pos.col);
            for (int i = 0; i < std::max(1, steps / 3); ++i) {
                s.mouseButton(dy < 0 ? 4 : 5, true);
                s.mouseButton(dy < 0 ? 4 : 5, false);
            }
        } else if (s.altScreen()) {
            // less, man and vim scroll with the arrows
            for (int i = 0; i < steps; ++i)
                s.key(dy < 0 ? TermKey::Up : TermKey::Down);
        } else {
            const long next = long(scroll_) - long(dy < 0 ? -steps : steps);
            scroll_ = std::size_t(std::clamp(next, 0l, long(s.scrollback())));
        }
        event.StopPropagation();
        break;
    }
    case Rml::EventId::Focus:
        focused_ = true;
        if (Rml::TextInputHandler* handler = GetContext()->GetTextInputHandler()) {
            if (!inputContext_)
                inputContext_ = std::make_unique<TerminalInputContext>(*this);
            handler->OnActivate(inputContext_.get());
        }
        if (Rml::SystemInterface* system = Rml::GetSystemInterface()) {
            Rml::Rectanglef box;
            if (inputContext_ && inputContext_->GetBoundingBox(box))
                system->ActivateKeyboard(box.TopLeft(), lineHeight_);
        }
        break;
    case Rml::EventId::Blur:
        focused_ = false;
        dragging_ = false;
        if (Rml::TextInputHandler* handler = GetContext()->GetTextInputHandler())
            handler->OnDeactivate(inputContext_.get());
        Rml::GetSystemInterface()->DeactivateKeyboard();
        break;
    default: break;
    }
}

bool TerminalElement::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    if (!session_)
        return false;
    const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
    const bool ctrl = event.GetParameter<int>("ctrl_key", 0) != 0;
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
    [[maybe_unused]] const bool meta = event.GetParameter<int>("meta_key", 0) != 0;

    // The clipboard
#ifdef __APPLE__
    const bool clipboard = meta && !ctrl && !alt;
#else
    const bool clipboard = ctrl && shift && !alt;
#endif
    if (clipboard && key == KI_C) {
        copy();
        return true;
    }
    if ((clipboard && key == KI_V) || (shift && !ctrl && !alt && key == KI_INSERT)) {
        paste();
        return true;
    }
#ifndef __APPLE__
    if (ctrl && !shift && !alt && key == KI_C && hasSelection_ && anchor_ != head_) {
        copy();
        hasSelection_ = false;
        return true;
    }
#endif
    if (onShortcut && onShortcut(event))
        return false; // the IDE's: let it bubble to the window's keymap
#ifdef __APPLE__
    if (meta)
        return false; // Cmd is the IDE's
#endif
    if (!session_->running())
        return false;
    TerminalScreen& s = session_->screen();
    unsigned mods = (shift ? unsigned(TermShift) : 0u) | (alt ? unsigned(TermAlt) : 0u) | (ctrl ? unsigned(TermCtrl) : 0u);

    std::optional<TermKey> special;
    switch (key) {
    case KI_RETURN:
    case KI_NUMPADENTER: special = TermKey::Enter; break;
    case KI_TAB: special = TermKey::Tab; break;
    case KI_BACK: special = TermKey::Backspace; break;
    case KI_ESCAPE: special = TermKey::Escape; break;
    case KI_UP: special = TermKey::Up; break;
    case KI_DOWN: special = TermKey::Down; break;
    case KI_LEFT: special = TermKey::Left; break;
    case KI_RIGHT: special = TermKey::Right; break;
    case KI_INSERT: special = TermKey::Insert; break;
    case KI_DELETE: special = TermKey::Delete; break;
    case KI_HOME: special = TermKey::Home; break;
    case KI_END: special = TermKey::End; break;
    case KI_PRIOR:
        if (shift && !s.altScreen()) { // Shift+Page Up scrolls back, as in most terminals
            scroll_ = std::min(s.scrollback(), scroll_ + std::size_t(std::max(1, s.rows() - 1)));
            return true;
        }
        special = TermKey::PageUp;
        break;
    case KI_NEXT:
        if (shift && !s.altScreen()) {
            scroll_ -= std::min(scroll_, std::size_t(std::max(1, s.rows() - 1)));
            return true;
        }
        special = TermKey::PageDown;
        break;
    default:
        if (key >= KI_F1 && key <= KI_F12)
            special = TermKey(int(TermKey::F1) + (key - KI_F1));
        break;
    }
    if (special) {
        typed();
        s.key(*special, mods);
        return true;
    }
    if (!ctrl && !alt)
        return true; // text comes as a text input event
    // Ctrl or Alt with a character: the character, with the modifier, from the key
    char32_t c = 0;
    if (key >= KI_A && key <= KI_Z)
        c = char32_t((shift && !ctrl ? 'A' : 'a') + (key - KI_A));
    else if (key >= KI_0 && key <= KI_9)
        c = char32_t('0' + (key - KI_0));
    else {
        switch (key) {
        case KI_SPACE: c = U' '; break;
        case KI_OEM_4: c = U'['; break;
        case KI_OEM_5: c = U'\\'; break;
        case KI_OEM_6: c = U']'; break;
        case KI_OEM_2: c = U'/'; break;
        case KI_OEM_MINUS: c = shift ? U'_' : U'-'; break;
        case KI_OEM_PLUS: c = U'='; break;
        case KI_OEM_PERIOD: c = U'.'; break;
        case KI_OEM_COMMA: c = U','; break;
        case KI_OEM_1: c = U';'; break;
        case KI_OEM_7: c = U'\''; break;
        case KI_OEM_3: c = U'`'; break;
        default: break;
        }
    }
    if (!c)
        return false;
#ifndef __APPLE__
    // AltGr arrives as Ctrl+Alt on Windows and Linux: it types a character, so leave it to the text input
    if (ctrl && alt)
        return false;
#endif
    typed();
    s.character(c, mods & ~unsigned(TermShift)); // Shift is in the character already
    return true;
}

void TerminalElement::onMouse(Rml::Event& event)
{
    if (!session_)
        return;
    TerminalScreen& s = session_->screen();
    const Rml::Vector2f mouse{event.GetParameter<float>("mouse_x", 0), event.GetParameter<float>("mouse_y", 0)};
    const int button = event.GetParameter<int>("button", 0);
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool toProgram = s.mouseReporting() && !shift && session_->running();
    switch (event.GetId()) {
    case Rml::EventId::Mousedown: {
        Focus();
        if (toProgram) {
            const Pos pos = cellAt(mouse);
            s.mouseMove(int(pos.line - std::min(pos.line, s.scrollback())), pos.col);
            s.mouseButton(button == 0 ? 1 : button == 1 ? 3 : 2, true);
            mouseButtons_ |= 1 << button;
            break;
        }
        if (button != 0)
            break;
        const double t = now();
        clicks_ = t - lastClick_ < 0.4 ? std::min(clicks_ + 1, 3) : 1;
        lastClick_ = t;
        const Pos pos = cellAt(mouse);
        dragging_ = true;
        dragMoved_ = false;
        if (clicks_ == 2) {
            selectWord(pos);
            hasSelection_ = true;
        } else if (clicks_ == 3) {
            anchor_ = {pos.line, 0};
            head_ = {pos.line, s.cols()};
            hasSelection_ = true;
        } else if (shift && hasSelection_) {
            head_ = pos;
        } else {
            anchor_ = head_ = pos;
            hasSelection_ = false;
        }
        break;
    }
    case Rml::EventId::Drag:
    case Rml::EventId::Mousemove: {
        if (toProgram) {
            if (mouseButtons_ || event.GetId() == Rml::EventId::Mousemove) {
                const Pos pos = cellAt(mouse);
                s.mouseMove(int(pos.line - std::min(pos.line, s.scrollback())), pos.col);
            }
            break;
        }
        if (dragging_ && clicks_ == 1) {
            const Pos pos = cellAt(mouse);
            if (!(pos == anchor_)) {
                head_ = pos;
                hasSelection_ = true;
                dragMoved_ = true;
            }
            break;
        }
        // Links under the mouse
        const Pos pos = cellAt(mouse);
        std::optional<TextLink> link = linkAt(pos);
        if (link)
            hoverLine_ = pos.line;
        const bool had = hover_.has_value();
        hover_ = std::move(link);
        if (had != hover_.has_value())
            SetClass("cm-terminal-link", hover_.has_value());
        break;
    }
    case Rml::EventId::Mouseup: {
        if (mouseButtons_) {
            s.mouseButton(button == 0 ? 1 : button == 1 ? 3 : 2, false);
            mouseButtons_ &= ~(1 << button);
            break;
        }
        const bool click = dragging_ && !dragMoved_ && clicks_ == 1 && button == 0;
        dragging_ = false;
        if (click && hover_ && onLink) {
            const TextLink link = *hover_;
            onLink(link);
        }
        break;
    }
    case Rml::EventId::Mouseout:
        if (hover_) {
            hover_.reset();
            SetClass("cm-terminal-link", false);
        }
        break;
    default: break;
    }
}

// --- Drawing ---

void TerminalElement::OnUpdate()
{
    if (!session_)
        return;
    session_->poll();
    const TerminalScreen& s = session_->screen();
    // Scrolled back, the view stays on the same text as new lines come
    if (s.scrollback() != seenScrollback_) {
        if (scroll_ > 0 && s.scrollback() > seenScrollback_)
            scroll_ = std::min(s.scrollback(), scroll_ + (s.scrollback() - seenScrollback_));
        seenScrollback_ = s.scrollback();
        hover_.reset();
    }
    if (s.version() != seenVersion_) {
        seenVersion_ = s.version();
        linkCache_.clear(); // a "cd" may have changed what a relative name is
    }
    if (focused_)
        GetContext()->RequestNextUpdate(0.5); // the cursor blinks
}

Paint TerminalElement::colorOf(const TermColor& color, bool foreground, bool bold) const
{
    switch (color.kind) {
    case TermColor::Kind::Default: return paintOf(foreground ? colors_.text : colors_.surfaceSunken);
    case TermColor::Kind::Indexed:
        if (color.index < 16)
            return ansi_[bold && foreground && color.index < 8 ? color.index + 8 : color.index];
        {
            std::uint8_t r, g, b;
            xtermColor(color.index, r, g, b);
            return paintOf(r, g, b);
        }
    case TermColor::Kind::Rgb: return paintOf(color.r, color.g, color.b);
    }
    return paintOf(colors_.text);
}

const TerminalElement::RowGlyphs& TerminalElement::glyphs(const TermLine& line, std::uint64_t hash)
{
    auto it = rowCache_.find(hash);
    if (it != rowCache_.end()) {
        it->second.frame = frame_;
        return it->second;
    }
    Rml::RenderManager& render = GetContext()->GetRenderManager();
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    static const Rml::String language;
    const Rml::TextShapingContext shaping{language};
    Rml::TexturedMeshList meshes;
    std::size_t col = 0;
    const std::size_t n = line.cells.size();
    while (col < n) {
        const TermCell& first = line.cells[col];
        if (first.width == 0 || !first.ch[0] || first.ch[0] == U' ' || (first.attrs & TermCell::Conceal)) {
            ++col;
            continue;
        }
        const bool bold = first.attrs & TermCell::Bold;
        const bool reverse = first.attrs & TermCell::Reverse;
        const Paint paint = reverse ? colorOf(first.bg, false, false) : colorOf(first.fg, true, bold);
        // A run of narrow characters drawn alike; a wide one is a run of its own, placed on its cells
        std::string run;
        std::size_t end = col;
        while (end < n) {
            const TermCell& c = line.cells[end];
            if (c.width != 1 && end > col)
                break;
            if ((c.attrs & (TermCell::Bold | TermCell::Reverse | TermCell::Conceal)) != (first.attrs & (TermCell::Bold | TermCell::Reverse | TermCell::Conceal)) ||
                !(c.fg == first.fg) || (reverse && !(c.bg == first.bg)))
                break;
            if (!c.ch[0])
                run += ' ';
            else {
                appendUtf8(run, c.ch[0]);
                if (c.ch[1])
                    appendUtf8(run, c.ch[1]);
            }
            ++end;
            if (c.width == 2)
                break;
        }
        const Rml::Vector2f position{std::round(float(col) * cellWidth_), baseline_};
        engine->GenerateString(render, bold ? bold_ : font_, bold ? boldEffects_ : effects_, run, position, paint, 1.f,
                               shaping, meshes);
        col = end;
    }
    // One draw call per texture
    std::vector<std::pair<Rml::Mesh, Rml::Texture>> joined;
    for (Rml::TexturedMesh& part : meshes) {
        auto j = std::find_if(joined.begin(), joined.end(), [&](const auto& x) { return x.second == part.texture; });
        if (j == joined.end()) {
            joined.emplace_back(std::move(part.mesh), part.texture);
            continue;
        }
        const int base = int(j->first.vertices.size());
        j->first.vertices.insert(j->first.vertices.end(), part.mesh.vertices.begin(), part.mesh.vertices.end());
        for (int index : part.mesh.indices)
            j->first.indices.push_back(base + index);
    }
    RowGlyphs row;
    row.frame = frame_;
    for (auto& [mesh, texture] : joined)
        row.parts.emplace_back(render.MakeGeometry(std::move(mesh)), texture);
    return rowCache_.emplace(hash, std::move(row)).first->second;
}

void TerminalElement::OnRender()
{
    if (!session_ || !updateMetrics())
        return;
    ++frame_;
    Rml::Context* context = GetContext();
    Rml::RenderManager& render = context->GetRenderManager();
    const float dp = context->GetDensityIndependentPixelRatio();
    if (session_->screen().rows() != fitRows() || session_->screen().cols() != fitCols())
        fit();
    const TerminalScreen& s = session_->screen();
    const Rml::Vector2f origin = GetAbsoluteOffset(Rml::BoxArea::Content).Round();
    const float width = GetClientWidth();
    const std::size_t top = topLine();
    const int rows = s.rows();

    auto quad = [](Rml::Mesh& mesh, float x, float y, float w, float h, Paint paint) {
        if (w > 0 && h > 0)
            Rml::MeshUtilities::GenerateQuad(mesh, {x, y}, {w, h}, paint);
    };
    const Pos selFrom = std::min(anchor_, head_), selTo = std::max(anchor_, head_);
    const bool selecting = hasSelection_ && !(anchor_ == head_);

    Rml::Mesh behind, front;
    std::vector<std::pair<float, std::uint64_t>> rowHashes;
    std::vector<TermLine> lines;
    lines.reserve(std::size_t(rows));
    for (int row = 0; row < rows; ++row) {
        const std::size_t index = top + std::size_t(row);
        if (index >= s.lineCount())
            break;
        lines.push_back(s.line(index));
        const TermLine& line = lines.back();
        const float y = origin.y + float(row) * lineHeight_;
        // Backgrounds
        for (std::size_t col = 0; col < line.cells.size();) {
            const TermCell& c = line.cells[col];
            const bool reverse = c.attrs & TermCell::Reverse;
            const TermColor& bg = reverse ? c.fg : c.bg;
            if (!reverse && bg.kind == TermColor::Kind::Default) {
                ++col;
                continue;
            }
            std::size_t end = col + 1;
            while (end < line.cells.size()) {
                const TermCell& d = line.cells[end];
                const bool dr = d.attrs & TermCell::Reverse;
                if (dr != reverse || !((dr ? d.fg : d.bg) == bg))
                    break;
                ++end;
            }
            const Paint paint = reverse ? colorOf(c.fg, true, c.attrs & TermCell::Bold) : colorOf(c.bg, false, false);
            quad(behind, origin.x + std::round(float(col) * cellWidth_), y, std::round(float(end) * cellWidth_) - std::round(float(col) * cellWidth_),
                 lineHeight_, paint);
            col = end;
        }
        // The selection
        if (selecting && index >= selFrom.line && index <= selTo.line) {
            const int a = index == selFrom.line ? selFrom.col : 0;
            const int z = index == selTo.line ? selTo.col : s.cols();
            quad(behind, origin.x + float(a) * cellWidth_, y, float(z - a) * cellWidth_, lineHeight_, paintOf(colors_.accent.color, 0.3f));
        }
        // Underlines and strike-through
        for (std::size_t col = 0; col < line.cells.size(); ++col) {
            const TermCell& c = line.cells[col];
            if (!(c.attrs & (TermCell::Underline | TermCell::Strike)) || c.width == 0)
                continue;
            const Paint paint = colorOf(c.fg, true, c.attrs & TermCell::Bold);
            const float x = origin.x + float(col) * cellWidth_, w = cellWidth_ * float(std::max<int>(1, c.width));
            if (c.attrs & TermCell::Underline)
                quad(front, x, y + baseline_ + std::round(2.f * dp), w, std::max(1.f, std::round(dp)), paint);
            if (c.attrs & TermCell::Strike)
                quad(front, x, y + std::round(lineHeight_ / 2), w, std::max(1.f, std::round(dp)), paint);
        }
        rowHashes.emplace_back(y, hashOf(line));
    }
    // The link under the mouse
    if (hover_ && hoverLine_ >= top && hoverLine_ < top + std::size_t(rows)) {
        const float y = origin.y + float(hoverLine_ - top) * lineHeight_;
        quad(front, origin.x + float(hover_->begin) * cellWidth_, y + baseline_ + std::round(2.f * dp),
             float(hover_->end - hover_->begin) * cellWidth_, std::max(1.f, std::round(dp)), paintOf(colors_.accent.color));
    }
    // The cursor: a block when focused, an outline when not; not while scrolled back past it
    const bool cursorShown = s.cursorVisible() && session_->running() && s.scrollback() + std::size_t(s.cursorRow()) >= top &&
                             s.scrollback() + std::size_t(s.cursorRow()) < top + std::size_t(rows);
    if (cursorShown) {
        const float x = origin.x + std::round(float(s.cursorCol()) * cellWidth_);
        const float y = origin.y + float(s.scrollback() + std::size_t(s.cursorRow()) - top) * lineHeight_;
        const Paint paint = paintOf(colors_.accent.color, focused_ ? 0.65f : 0.9f);
        if (focused_) {
            quad(behind, x, y, std::round(cellWidth_), lineHeight_, paint);
        } else {
            const float t = std::max(1.f, std::round(dp));
            quad(front, x, y, std::round(cellWidth_), t, paint);
            quad(front, x, y + lineHeight_ - t, std::round(cellWidth_), t, paint);
            quad(front, x, y, t, lineHeight_, paint);
            quad(front, x + std::round(cellWidth_) - t, y, t, lineHeight_, paint);
        }
    }
    // The scrollbar's thumb, when there's scrollback
    if (s.scrollback() > 0 && !s.altScreen()) {
        const float bar = std::round(4.f * dp);
        const float height = GetClientHeight();
        const float total = float(s.lineCount());
        const float thumb = std::max(std::round(16.f * dp), height * float(rows) / total);
        const float y = origin.y + (height - thumb) * float(top) / std::max(1.f, float(s.scrollback()));
        quad(front, origin.x + width - bar - std::round(2.f * dp), y, bar, thumb, paintOf(colors_.text, scroll_ > 0 ? 0.35f : 0.15f));
    }

    if (!behind.vertices.empty())
        render.MakeGeometry(std::move(behind)).Render({0, 0});
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const RowGlyphs& g = glyphs(lines[i], rowHashes[i].second);
        for (const auto& [geometry, texture] : g.parts)
            const_cast<Rml::Geometry&>(geometry).Render({origin.x, rowHashes[i].first}, texture);
    }
    if (!front.vertices.empty())
        render.MakeGeometry(std::move(front)).Render({0, 0});

    // Rows not drawn for a while go
    if (rowCache_.size() > std::size_t(rows) * 6)
        for (auto it = rowCache_.begin(); it != rowCache_.end();)
            it = it->second.frame + 120 < frame_ ? rowCache_.erase(it) : std::next(it);
}

} // namespace cm
