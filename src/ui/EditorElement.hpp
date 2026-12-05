#pragma once

// <cm-editor>: the code editor. A custom RmlUi element that lays out and draws its own text, because RmlUi's text
// elements are made for forms and pages, not for million-line files with a color per token.
//
// - Draws only the lines on screen. Each line's glyph geometry is made once through RmlUi's font engine (so it uses
//   the kit's fonts, DPI and texture atlas) and cached until the line, its colors or the font change. Scrolling
//   reuses the cache and only moves it.
// - Monospace layout: every character is one cell, a tab goes to the next tab stop. Columns and x positions are
//   exact without measuring text.
// - Keyboard, mouse, wheel and IME input go through the element's own listener, which stops them so the document
//   doesn't also use Tab and the arrows to move focus.
//
// RCSS: give it a size (flex: 1 or a height), a monospace font-family, font-size and line-height, plus focus: auto,
// tab-index: auto and drag: drag.

#include "core/TextBuffer.hpp"
#include "lsp/LspClient.hpp"
#include "syntax/Syntax.hpp"

#include <tmui/theme/Types.hpp>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/Texture.h>

#include <chrono>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace cm {

class EditorInputContext;

/** A color ready to draw (premultiplied), always made from the theme's colors */
using Paint = Rml::ColourbPremultiplied;

/** Timings the spike reports */
struct EditorStats {
    double lastRenderMs = 0;     // CPU time of the last OnRender
    int linesBuilt = 0;          // line geometries made in the last OnRender
    double lastHighlightMs = 0;  // the last highlight query
    std::size_t cachedLines = 0;
};

class EditorElement : public Rml::Element, private Rml::EventListener {
public:
    RMLUI_RTTI_DeclareWithParent(EditorElement, Rml::Element)

    explicit EditorElement(const Rml::String& tag);
    ~EditorElement() override;

    /** Registers <cm-editor>; call once after Rml::Initialise */
    static void registerElement();

    void setText(std::string text);
    const TextBuffer& buffer() const { return buffer_; }

    void setColors(const tmui::Colors& colors);
    /** Highlighting; the editor keeps the tree up to date as text changes */
    void setSyntax(std::unique_ptr<Syntax> syntax);
    Syntax* syntax() const { return syntax_.get(); }
    /** Drops cached line geometry, after the tree changed under it (a background parse arrived) */
    void invalidateLines();

    /** Squiggles. [utf8] says whether the characters are UTF-8 bytes (else UTF-16 units) */
    void setDiagnostics(std::vector<Diagnostic> diagnostics, bool utf8);
    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }

    /** Runs after every change to the text */
    void onChange(std::function<void()> handler) { changeHandler_ = std::move(handler); }

    // Caret and selection, as byte offsets
    std::size_t caret() const { return caret_; }
    std::size_t anchor() const { return anchor_; }
    void setCaret(std::size_t offset, bool extend = false);
    std::size_t caretLine() const { return buffer_.lineOf(caret_); }
    /** 1-based column in characters, for the status bar */
    std::size_t caretColumn() const;

    // Editing, as typing does it: replaces the selection and is undoable
    void insertText(std::string_view text);
    void undo();
    void redo();
    void selectAll();
    void copy();
    void cut();
    void paste();

    void setTabSize(int size);
    void setInsertSpaces(bool spaces) { insertSpaces_ = spaces; }
    /** What Enter inserts: "\n", or "\r\n" for files that use it */
    void setLineEnding(std::string newline) { newline_ = std::move(newline); }
    /** Gives the editor keyboard focus */
    void focusEditor() { Focus(true); }

    float scrollY() const { return scrollY_; }
    void scrollTo(float y);
    void scrollBy(float dy) { scrollTo(scrollY_ + dy); }
    float lineHeight() const { return lineHeight_; }
    float contentHeight() const;

    /** The IME composition range in the caret's line (codepoints), for tests */
    std::pair<int, int> composition() const { return {compositionStart_, compositionEnd_}; }

    const EditorStats& stats() const { return stats_; }

protected:
    void OnRender() override;
    void OnUpdate() override;
    void OnResize() override;

private:
    friend class EditorInputContext;

    struct LineGeometry {
        std::vector<std::pair<Rml::Geometry, Rml::Texture>> parts;
    };
    struct EditRecord {
        std::size_t offset;
        std::string removed;
        std::string inserted;
        std::size_t caretBefore, anchorBefore;
    };

    void ProcessEvent(Rml::Event& event) override;
    bool onKey(Rml::Event& event);
    void onMouse(Rml::Event& event);

    /** Replaces [offset, offset + count) with [text]: the buffer, syntax, undo, diagnostics */
    void replace(std::size_t offset, std::size_t count, std::string_view text, bool recordUndo = true);
    void eraseSelection();
    bool hasSelection() const { return caret_ != anchor_; }
    std::string selectedText() const;
    void moveVertically(int lines, bool extend);
    void moveHorizontally(int direction, bool word, bool extend);
    void ensureCaretVisible();
    void caretMoved(bool moveInputArea = true);

    bool updateMetrics();
    float textLeft() const { return gutterWidth_; }
    /** Byte offset under a point in element coordinates */
    std::size_t offsetAt(Rml::Vector2f local) const;
    /** x of a byte offset within its line, in cells */
    std::size_t columnOf(std::size_t offset) const;
    std::size_t offsetAtColumn(std::size_t line, float column) const;

    void buildLines(std::size_t first, std::size_t last);
    Paint colorOfKind(HighlightKind kind) const;

    TextBuffer buffer_;
    std::unique_ptr<Syntax> syntax_;
    std::vector<Paint> kindColors_;
    tmui::Colors colors_{};

    std::size_t caret_ = 0;
    std::size_t anchor_ = 0;
    float preferredColumn_ = -1;
    float scrollY_ = 0;
    float scrollX_ = 0;
    bool dragging_ = false;

    std::vector<EditRecord> undo_;
    std::vector<EditRecord> redo_;
    std::chrono::steady_clock::time_point lastTyping_{};

    std::vector<Diagnostic> diagnostics_;
    bool diagnosticsUtf8_ = true;

    // Font and layout, in physical pixels
    Rml::FontFaceHandle font_ = 0;
    Rml::FontEffectsHandle fontEffects_ = 0;
    int fontVersion_ = -1;
    float lineHeight_ = 18;
    float cellWidth_ = 8;
    float baseline_ = 13;
    float gutterWidth_ = 40;
    std::size_t gutterDigits_ = 0;
    int tabSize_ = 4;
    std::string newline_ = "\n";
    bool enterPending_ = false;
    bool insertSpaces_ = true;

    std::unordered_map<std::size_t, LineGeometry> lines_;
    std::unordered_map<std::size_t, LineGeometry> numbers_;

    std::unique_ptr<EditorInputContext> inputContext_;
    int compositionStart_ = 0, compositionEnd_ = 0;
    std::chrono::steady_clock::time_point caretBlinkStart_ = std::chrono::steady_clock::now();
    bool focused_ = false;

    std::function<void()> changeHandler_;
    EditorStats stats_;
};

} // namespace cm
