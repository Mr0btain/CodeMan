#pragma once

// <cm-editor>: the code editor. A custom RmlUi element that lays out and draws its own text, because RmlUi's text
// elements are made for forms and pages, not for million-line files with a color per token.
//
// - The text, carets and editing live in an EditModel; this element shows it and turns keys and the mouse into model
//   calls. Shortcuts for editor commands come from the keymap through onShortcut, before the element's own keys.
// - Draws only the rows on screen. Each line's glyph geometry is made once through RmlUi's font engine (so it uses
//   the kit's fonts, DPI and texture atlas) and cached until the line, its colors or the font change.
// - Monospace layout (TextLayout): columns and x positions are exact without measuring text. Soft wrap splits lines
//   into rows; with it off, a row is a line.
// - Layers, back to front: current line, indent guides, search matches, selections, bracket match, text,
//   squiggles, carets, then the gutter and the scrollbars with their markers.
//
// RCSS: give it a size (flex: 1 or a height), a monospace font-family, font-size and line-height, plus focus: auto,
// tab-index: auto and drag: drag.

#include "editor/EditModel.hpp"
#include "lsp/LspClient.hpp"
#include "syntax/Syntax.hpp"
#include "ui/TextLayout.hpp"
#include "vcs/LineDiff.hpp"

#include <tmui/theme/Types.hpp>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/Texture.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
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
    const TextBuffer& buffer() const { return model_.buffer(); }
    EditModel& model() { return model_; }
    const EditModel& model() const { return model_; }

    void setColors(const tmui::Colors& colors);
    /** Highlighting; the editor keeps the tree up to date as text changes */
    void setSyntax(std::unique_ptr<Syntax> syntax);
    Syntax* syntax() const { return syntax_.get(); }
    /** Drops cached line geometry, after the tree changed under it (a background parse arrived) */
    void invalidateLines();

    /** Squiggles. [utf8] says whether the characters are UTF-8 bytes (else UTF-16 units) */
    void setDiagnostics(std::vector<Diagnostic> diagnostics, bool utf8);
    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }

    /** A language server's word on what a span is, over tree-sitter's colors: [kind] indexes the names given with it */
    struct SemanticSpan {
        std::size_t start;
        std::size_t end;
        std::uint16_t kind;
    };
    /**
     * Semantic highlighting: [spans] sorted by start, not overlapping; [kinds] are highlight capture names
     * ("function.method", "variable.parameter"), colored like tree-sitter's. Spans move with edits until replaced
     */
    void setSemanticTokens(std::vector<SemanticSpan> spans, std::vector<std::string> kinds);
    const std::vector<SemanticSpan>& semanticTokens() const { return semantic_; }
    const std::vector<std::string>& semanticKinds() const { return semanticKinds_; }

    /** Text the editor shows that isn't in the file: parameter names and deduced types */
    struct InlayHint {
        std::size_t offset;
        std::string label;
        /** It belongs to the text after it (a parameter name): a caret at [offset] shows after it */
        bool before = false;
        bool padLeft = false;
        bool padRight = false;
    };
    /** [hints] sorted by offset; they move with edits until replaced. Not shown while soft wrap is on */
    void setInlayHints(std::vector<InlayHint> hints);
    const std::vector<InlayHint>& inlayHints() const { return inlays_; }
    /** The first and last lines on screen */
    std::pair<std::size_t, std::size_t> visibleLines() const;

    /** Search matches to mark, sorted; [current] is drawn stronger (npos for none) */
    void setSearchMatches(std::vector<std::pair<std::size_t, std::size_t>> matches, std::size_t current = std::size_t(-1));

    /** What the editor shows besides the text */
    struct Display {
        bool lineNumbers = true;
        /** Dots for spaces, arrows for tabs */
        bool whitespace = false;
        bool indentGuides = true;
        bool currentLine = true;
        bool caretBlink = true;
        bool operator==(const Display&) const = default;
    };
    void setDisplay(Display display);
    const Display& display() const { return display_; }
    /**
     * The editor's font: a loaded font family (empty: the kit's monospace font), a size in dp and a line height as a
     * multiple of the size (0 for either: the kit's)
     */
    void setFont(const std::string& family, float size, float lineHeight);
    /** Typing an opening bracket or quote adds the closing one */
    void setAutoClose(bool autoClose) { model_.autoClose = autoClose; }

    /** How the uses of the symbol at the caret are marked: [color] (the theme's text color if unset) at [alpha] */
    struct OccurrenceStyle {
        bool enabled = true;
        std::optional<tmui::Color> color;
        float alpha = 0.16f;
    };
    void setOccurrenceStyle(OccurrenceStyle style) { occurrenceStyle_ = style; }
    /**
     * The uses of the symbol at the caret, from a language server, for the text as it was at [version]. Shown while
     * the text is unchanged and the caret is in one of them; otherwise the editor marks the word at the caret (or the
     * selected text) wherever it appears on screen
     */
    void setOccurrences(std::vector<std::pair<std::size_t, std::size_t>> ranges, std::uint64_t version);
    /** The ranges marked as the symbol's uses in the last frame, for tests */
    const std::vector<std::pair<std::size_t, std::size_t>>& shownOccurrences() const { return shownOccurrences_; }

    /** Runs after every change to the text */
    void onChange(std::function<void()> handler) { changeHandler_ = std::move(handler); }
    /** Runs after the carets or selections move */
    void onCaretMove(std::function<void()> handler) { caretHandler_ = std::move(handler); }
    /** Runs for each change to the text, in order, as the model applies it (language servers want each one) */
    void onTextChange(std::function<void(const TextChange&)> handler) { textChangeHandler_ = std::move(handler); }
    /** A breakpoint's dot in the gutter, on its line */
    struct GutterBreakpoint {
        std::size_t line = 0;
        bool enabled = true;
        /** A session runs and the debugger couldn't place it: drawn hollow */
        bool unverified = false;
        /** It has a condition or a hit count: a bar across the dot */
        bool conditional = false;
        /** A logpoint, which logs instead of stopping: a diamond */
        bool log = false;
        bool operator==(const GutterBreakpoint&) const = default;
    };
    /** The breakpoints to draw; they're the caller's, moved by it as the text changes */
    void setBreakpoints(std::vector<GutterBreakpoint> breakpoints);
    const std::vector<GutterBreakpoint>& breakpoints() const { return breakpoints_; }
    /**
     * Lines changed since the last commit, as bars between the line numbers and the fold markers: added green,
     * modified blue, and a small wedge where lines were deleted. The caller recomputes them as the text changes
     */
    void setLineChanges(std::vector<LineChange> changes);
    const std::vector<LineChange>& lineChanges() const { return lineChanges_; }
    /**
     * Text in a column left of the line numbers, one per line (git blame's author and date); lines past the end have
     * none. Empty takes the column away
     */
    void setAnnotations(std::vector<std::string> lines);
    const std::vector<std::string>& annotations() const { return annotations_; }
    /** A click on a line's annotation, with the line */
    void onAnnotationClick(std::function<void(std::size_t line)> handler) { annotationClickHandler_ = std::move(handler); }
    /** Lines shaded behind the text, as a diff shows them; a shade of no lines is a rule between two */
    struct LineShade {
        enum class Tone { Added, Removed, Changed };
        std::size_t line = 0;
        std::size_t count = 0;
        Tone tone = Tone::Changed;
        bool operator==(const LineShade&) const = default;
    };
    void setLineShades(std::vector<LineShade> shades) { lineShades_ = std::move(shades); }
    const std::vector<LineShade>& lineShades() const { return lineShades_; }
    /** The line a debugged program is stopped at, marked in the gutter and behind the text; npos for none */
    void setExecutionLine(std::size_t line);
    std::size_t executionLine() const { return executionLine_; }
    /** A debugged program's values, drawn after the end of their line ("x = 3, p = {...}") */
    struct LineValue {
        std::size_t line = 0;
        std::string text;
        bool operator==(const LineValue&) const = default;
    };
    /** The values to show; any change to the text takes them away, as they may no longer be true */
    void setLineValues(std::vector<LineValue> values);
    const std::vector<LineValue>& lineValues() const { return lineValues_; }
    /** A click on a line number (not a fold marker), with the line; true if it did something (a breakpoint) */
    void onGutterClick(std::function<bool(std::size_t line)> handler) { gutterClickHandler_ = std::move(handler); }
    /** A right click on a line number, with the line; true if it did something (edit the breakpoint there) */
    void onGutterContextClick(std::function<bool(std::size_t line)> handler) { gutterContextHandler_ = std::move(handler); }

    /** Ctrl+click (Cmd+click on macOS) in the text, with the offset clicked; true if it did something */
    void onModifierClick(std::function<bool(std::size_t offset)> handler) { modifierClickHandler_ = std::move(handler); }
    /** Gets each keydown first; true if it ran a command for it */
    void onShortcut(std::function<bool(Rml::Event&)> handler) { shortcutHandler_ = std::move(handler); }

    // The primary caret, as byte offsets
    std::size_t caret() const { return model_.primary().caret; }
    std::size_t anchor() const { return model_.primary().anchor; }
    void setCaret(std::size_t offset, bool extend = false);
    /** Selects [from, to) and scrolls it into view, in the middle of the screen if it's far away */
    void select(std::size_t from, std::size_t to);
    std::size_t caretLine() const { return buffer().lineOf(caret()); }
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
    /** Runs a model command, then scrolls the caret into view */
    void run(const std::function<void(EditModel&)>& command);

    void setTabSize(int size);
    void setInsertSpaces(bool spaces) { model_.insertSpaces = spaces; }
    /** What Enter inserts: "\n", or "\r\n" for files that use it */
    void setLineEnding(std::string newline) { model_.newline = std::move(newline); }
    void setLanguage(LanguageConfig config) { model_.language = std::move(config); }
    void setReadOnly(bool readOnly) { model_.readOnly = readOnly; }
    bool readOnly() const { return model_.readOnly; }
    void setSoftWrap(bool wrap);
    bool softWrap() const { return wrap_; }
    /** Gives the editor keyboard focus */
    void focusEditor() { Focus(true); }

    float scrollY() const { return scrollY_; }
    void scrollTo(float y);
    void scrollBy(float dy) { scrollTo(scrollY_ + dy); }
    /** Scrolls so the caret is on screen; [center] puts it in the middle if it isn't already */
    void revealCaret(bool center = false);
    float lineHeight() const { return lineHeight_; }
    /** The offset of the character under [point] (window coordinates), or nullopt outside the text or past a line's end */
    std::optional<std::size_t> textOffsetAt(Rml::Vector2f point) const;
    /** The top left of [offset]'s cell, in window coordinates */
    Rml::Vector2f pointOf(std::size_t offset) const;
    float contentHeight() const;
    /** Rows (lines, or wrapped rows) in the document */
    std::size_t rowCount() const;

    // Folding. Regions come from the syntax tree (Syntax::folds); a collapsed one hides the lines strictly between its
    // first and last. Collapsed regions follow edits above them and open when an edit or a caret goes inside
    /** The regions that can fold now. Collapsed ones that still exist (by first line) stay collapsed */
    void setFoldRegions(std::vector<FoldRange> regions);
    const std::vector<FoldRange>& foldRegions() const { return foldRegions_; }
    const std::vector<FoldRange>& collapsedFolds() const { return collapsed_; }
    /** Collapses the innermost open region holding [line]; false if there's none */
    bool collapseAt(std::size_t line);
    /** Opens the collapsed region starting on [line], or else the innermost one holding it */
    bool expandAt(std::size_t line);
    /** Collapses or opens the region starting on [line] (the gutter's marker) */
    bool toggleFoldAt(std::size_t line);
    void collapseAll();
    void expandAll();
    bool lineHidden(std::size_t line) const { return !collapsed_.empty() && line < rows_.lineCount() && rows_.rows(line) == 0; }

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
    /** A place on screen in the document: the row, and x in cells */
    struct Visual {
        std::size_t row;
        float x;
    };
    enum class Drag { None, Text, Words, Lines, Column, ScrollV, ScrollH };

    void ProcessEvent(Rml::Event& event) override;
    bool onKey(Rml::Event& event);
    void onMouse(Rml::Event& event);

    void changed(const TextChange& change);
    void caretMoved(bool moveInputArea = true);
    void ensureCaretVisible();
    /** Up and down by rows (wrapped rows when wrapping) */
    void moveVertically(int rows, bool extend);

    // Layout
    bool updateMetrics();
    float textLeft() const { return gutterWidth_; }
    float textWidth() const;
    float textHeight() const;
    float scrollbarSize() const;
    const LineWrap& wrapOf(std::size_t line) const;
    void rewrap();
    void rewrapLine(std::size_t line);
    std::size_t rowOfLine(std::size_t line) const { return mapped() ? rows_.rowOf(line) : line; }
    /** Rows aren't lines one to one: soft wrap is on, or something is folded */
    bool mapped() const { return wrap_ || !collapsed_.empty(); }
    /** Lays the rows out again after the collapsed regions changed */
    void relayoutFolds();
    /** Zero rows for the lines collapsed regions hide */
    void applyFolds();
    /** Opens collapsed regions hiding a caret */
    void revealCarets();
    /** Moves collapsed regions and fold regions for an edit; opens those it touches. True if any opened */
    bool shiftFolds(std::size_t line, std::size_t removedLines, std::size_t insertedLines);
    std::size_t lineOfRow(std::size_t row) const;
    Visual visualOf(std::size_t offset) const;
    std::size_t offsetAtVisual(std::size_t row, float x) const;
    /** x range of a row's text, in cells, and whether it's the last row of its line */
    void rowExtent(std::size_t row, float& x0, float& x1, bool& lineEnd) const;
    /** Byte offset under a point in element coordinates */
    std::size_t offsetAt(Rml::Vector2f local) const;
    Visual visualAt(Rml::Vector2f local) const;
    float maxScrollY() const;
    float maxScrollX() const;

    void buildLines(std::size_t first, std::size_t last);
    Paint colorOfKind(HighlightKind kind) const;
    /** The color for a highlight capture name, from the kit's palette */
    tmui::Color colorOfCapture(const std::string& kind) const;
    /** Moves semantic spans and inlay hints for an edit; drops those it touched */
    void shiftAnnotations(const TextChange& change);
    bool showInlays() const { return !wrap_ && !inlays_.empty(); }
    /** Indexes [first, last) into inlays_ of the hints in [line] */
    std::pair<std::size_t, std::size_t> inlaysOf(std::size_t line) const;
    /** Cells the hints in [line] take before [offset] (a hint at [offset] counts if it's a "before" one) */
    std::size_t inlayCellsBefore(std::size_t line, std::size_t offset) const;

    EditModel model_;
    std::unique_ptr<Syntax> syntax_;
    SyntaxEdit syntaxEdit_{};
    std::vector<Paint> kindColors_;
    std::vector<SemanticSpan> semantic_;
    std::vector<std::string> semanticKinds_;
    std::vector<Paint> semanticColors_;
    std::vector<InlayHint> inlays_;
    /** Each hint's width in cells, padding included */
    std::vector<std::size_t> inlayCells_;
    tmui::Colors colors_{};

    float scrollY_ = 0;
    float scrollX_ = 0;
    Drag drag_ = Drag::None;
    Rml::Vector2f dragLocal_{};
    Visual dragStart_{};
    std::size_t dragAnchorFrom_ = 0, dragAnchorTo_ = 0;
    float dragGrab_ = 0;
    std::chrono::steady_clock::time_point lastClick_{};
    Rml::Vector2f lastClickAt_{};
    int clickCount_ = 0;
    int hoverArea_ = -1;

    std::vector<Diagnostic> diagnostics_;
    bool diagnosticsUtf8_ = true;
    std::vector<std::pair<std::size_t, std::size_t>> matches_;
    std::size_t currentMatch_ = std::size_t(-1);
    OccurrenceStyle occurrenceStyle_;
    std::vector<std::pair<std::size_t, std::size_t>> serverOccurrences_;
    std::uint64_t serverOccurrencesVersion_ = std::uint64_t(-1);
    std::vector<std::pair<std::size_t, std::size_t>> shownOccurrences_;
    /** What to mark at the caret: the ranges, and whether they come from the text alone */
    void findOccurrences(std::size_t first, std::size_t last);

    // Font and layout, in physical pixels
    Rml::FontFaceHandle font_ = 0;
    Rml::FontEffectsHandle fontEffects_ = 0;
    int fontVersion_ = -1;
    float lineHeight_ = 18;
    float cellWidth_ = 8;
    float baseline_ = 13;
    float gutterWidth_ = 40;
    std::size_t gutterDigits_ = 0;
    bool enterPending_ = false;
    /** Widest line seen while drawing, in cells: sizes the horizontal scrollbar */
    std::size_t widestSeen_ = 0;

    bool wrap_ = false;
    std::size_t wrapWidth_ = 0;
    RowMap rows_;
    std::vector<FoldRange> foldRegions_; // by first line
    std::vector<FoldRange> collapsed_;   // by first line
    mutable std::unordered_map<std::size_t, LineWrap> wrapCache_;

    // Bracket match for the primary caret, cached by text version and caret
    mutable std::uint64_t bracketVersion_ = std::uint64_t(-1);
    mutable std::size_t bracketCaret_ = std::size_t(-1);
    mutable std::optional<std::pair<std::size_t, std::size_t>> bracket_;

    std::unordered_map<std::size_t, LineGeometry> lines_;
    std::unordered_map<std::size_t, LineGeometry> numbers_;
    std::vector<std::string> annotations_;
    /** The annotation column's width in cells, 0 without one */
    std::size_t annotationCells_ = 0;
    float annotationWidth() const { return float(annotationCells_) * cellWidth_; }
    std::unordered_map<std::size_t, LineGeometry> annotationMeshes_;
    std::function<void(std::size_t)> annotationClickHandler_;
    std::vector<LineValue> lineValues_;
    std::unordered_map<std::size_t, LineGeometry> valueMeshes_;

    std::unique_ptr<EditorInputContext> inputContext_;
    int compositionStart_ = 0, compositionEnd_ = 0;
    std::chrono::steady_clock::time_point caretBlinkStart_ = std::chrono::steady_clock::now();
    bool focused_ = false;
    Display display_;

    std::function<void()> changeHandler_;
    std::function<void(const TextChange&)> textChangeHandler_;
    std::function<bool(std::size_t)> modifierClickHandler_;
    std::function<bool(std::size_t)> gutterClickHandler_;
    std::function<bool(std::size_t)> gutterContextHandler_;
    std::vector<GutterBreakpoint> breakpoints_;
    std::size_t executionLine_ = std::size_t(-1);
    std::vector<LineChange> lineChanges_;
    std::vector<LineShade> lineShades_;
    std::function<void()> caretHandler_;
    std::function<bool(Rml::Event&)> shortcutHandler_;
    EditorStats stats_;
};

} // namespace cm
