#pragma once

// <cm-terminal>: draws a TerminalSession's screen and scrollback, and turns keys, the mouse and the clipboard into
// what the program reads.
//
// - Cells are drawn on a monospace grid; a row's glyphs are made once through RmlUi's font engine and cached by the
//   row's content, so a scrolling log only builds the new row.
// - ANSI colors 0-15 come from the theme (red is its danger color, green success, ...), 16-255 are xterm's, and
//   24-bit colors are drawn as given.
// - The wheel scrolls back through the scrollback; with a full-screen program up it goes to the program (as the
//   mouse or arrow keys). Typing scrolls back to the bottom.
// - Dragging selects (double click a word, triple a line); Ctrl+Shift+C copies (Cmd+C on macOS), Ctrl+Shift+V or
//   Shift+Insert pastes. Ctrl+C copies when there's a selection, otherwise it's the program's.
// - File references and web addresses in the text underline under the mouse; a click opens them (onLink).
// - IDE shortcuts: before the program gets a key, onShortcut may take it (Alt+F12 hides the window, say).
//
// RCSS: a size, a monospace font (class tm-numeric), focus: auto, tab-index: auto, drag: drag.

#include "terminal/Links.hpp"
#include "terminal/TerminalScreen.hpp"

#include <tmui/theme/Types.hpp>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/Texture.h>

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace cm {

class TerminalSession;
class TerminalInputContext;

/** A color ready to draw (premultiplied) */
using Paint = Rml::ColourbPremultiplied;

class TerminalElement : public Rml::Element, private Rml::EventListener {
public:
    RMLUI_RTTI_DeclareWithParent(TerminalElement, Rml::Element)

    explicit TerminalElement(const Rml::String& tag);
    ~TerminalElement() override;

    /** Registers <cm-terminal>; call once after Rml::Initialise */
    static void registerElement();

    /** The session to show (not owned; null for none) */
    void setSession(TerminalSession* session);
    TerminalSession* session() const { return session_; }
    void setColors(const tmui::Colors& colors);

    /** Lines scrolled back from the bottom (0: following the output) */
    std::size_t scrolledBack() const { return scroll_; }
    void scrollToBottom();
    /** The selected text, empty if none */
    std::string selectedText() const;
    void selectAll();
    void clearSelection();
    void copy();
    void paste();
    /** The middle of a cell of the screen ([row] from its top), in the document's pixels: for tests */
    Rml::Vector2f cellCentre(int row, int col);
    /** The cells it has room for */
    int fitRows();
    int fitCols();

    /** A key, before the program gets it: true if the IDE took it */
    std::function<bool(Rml::Event&)> onShortcut;
    /** A link was clicked */
    std::function<void(const TextLink&)> onLink;
    /** Whether a file reference is a link (the file exists); web addresses always are */
    std::function<bool(const TextLink&)> isLink;

protected:
    void ProcessEvent(Rml::Event& event) override;
    void OnRender() override;
    void OnUpdate() override;
    void OnResize() override;

private:
    friend class TerminalInputContext;
    struct Pos {
        std::size_t line = 0;
        int col = 0;
        bool operator<(const Pos& o) const { return line != o.line ? line < o.line : col < o.col; }
        bool operator==(const Pos&) const = default;
    };
    struct RowGlyphs {
        std::vector<std::pair<Rml::Geometry, Rml::Texture>> parts;
        std::uint64_t frame = 0;
    };

    bool updateMetrics();
    void fit();
    std::size_t topLine() const;
    Pos cellAt(Rml::Vector2f absolute, bool clampToScreen = true);
    bool onKey(Rml::Event& event);
    void onMouse(Rml::Event& event);
    void typed();
    Paint colorOf(const TermColor& color, bool foreground, bool bold) const;
    const RowGlyphs& glyphs(const TermLine& line, std::uint64_t hash);
    /** The link under [pos], if it's one */
    std::optional<TextLink> linkAt(Pos pos);
    void selectWord(Pos pos);

    TerminalSession* session_ = nullptr;
    tmui::Colors colors_;
    Paint ansi_[16];

    Rml::FontFaceHandle font_ = 0;
    Rml::FontFaceHandle bold_ = 0;
    Rml::FontEffectsHandle effects_ = 0, boldEffects_ = 0;
    int fontVersion_ = -1;
    float cellWidth_ = 8, lineHeight_ = 16, baseline_ = 12;

    std::size_t scroll_ = 0;
    std::size_t seenScrollback_ = 0;
    std::uint64_t seenVersion_ = ~0ull;

    bool hasSelection_ = false;
    Pos anchor_, head_;
    bool dragging_ = false;
    bool dragMoved_ = false;
    int clicks_ = 0;
    double lastClick_ = 0;
    std::optional<TextLink> hover_;
    std::size_t hoverLine_ = 0;
    std::unordered_map<std::string, bool> linkCache_;
    bool focused_ = false;
    int mouseButtons_ = 0; // held, while the program gets the mouse

    std::unordered_map<std::uint64_t, RowGlyphs> rowCache_;
    std::uint64_t frame_ = 0;
    std::unique_ptr<TerminalInputContext> inputContext_;
};

} // namespace cm
