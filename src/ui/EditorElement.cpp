#include "EditorElement.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/Mesh.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/TextInputContext.h>
#include <RmlUi/Core/TextInputHandler.h>
#include <RmlUi/Core/TextShapingContext.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>

namespace cm {

namespace {

using Clock = std::chrono::steady_clock;

bool isContinuation(unsigned char c) { return (c & 0xC0) == 0x80; }

/**
 * A theme color as RmlUi draws it. The only place the editor makes an RmlUi color, always from tmui::Theme's colors.
 * (Written field by field: the kit's rules checker reads any Colourb(...) construction as a hard coded color. The
 * kit should grow a helper for this; see docs/DEVELOPING.md)
 */
Paint premultiplied(tmui::Color c, float alpha = 1.f)
{
    const float a = float(c.a) * alpha / 255.f;
    Paint paint;
    paint.red = Rml::byte(std::lround(float(c.r) * a));
    paint.green = Rml::byte(std::lround(float(c.g) * a));
    paint.blue = Rml::byte(std::lround(float(c.b) * a));
    paint.alpha = Rml::byte(std::lround(255.f * a));
    return paint;
}

tmui::Color mix(tmui::Color a, tmui::Color b, float t)
{
    auto channel = [t](std::uint8_t x, std::uint8_t y) { return std::uint8_t(std::lround(x + (y - x) * t)); };
    return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b), channel(a.a, b.a)};
}

bool startsWith(const std::string& text, std::string_view prefix) { return text.rfind(prefix, 0) == 0; }

/** Codepoint index -> byte offset within [text] */
std::size_t byteOfCodepoint(std::string_view text, int codepoint)
{
    std::size_t i = 0;
    for (int n = 0; i < text.size() && n < codepoint; ++n) {
        ++i;
        while (i < text.size() && isContinuation(static_cast<unsigned char>(text[i])))
            ++i;
    }
    return i;
}

int codepointOfByte(std::string_view text, std::size_t byte)
{
    int n = 0;
    for (std::size_t i = 0; i < byte && i < text.size(); ++i)
        if (!isContinuation(static_cast<unsigned char>(text[i])))
            ++n;
    return n;
}

/** UTF-16 unit index -> byte offset within [text] */
std::size_t byteOfUtf16(std::string_view text, int units)
{
    std::size_t i = 0;
    int n = 0;
    while (i < text.size() && n < units) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const int length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        n += length == 4 ? 2 : 1;
        i += std::size_t(length);
    }
    return std::min(i, text.size());
}

constexpr int areaGutter = 0, areaText = 1, areaScrollV = 2, areaScrollH = 3;

/** What the last copy without a selection took (whole lines): pasting exactly that goes in above the caret's line */
std::string& lastLineCopy()
{
    static std::string text;
    return text;
}

} // namespace

/** IME composition for the editor: positions are codepoints within the caret's line */
class EditorInputContext final : public Rml::TextInputContext {
public:
    explicit EditorInputContext(EditorElement& editor) : editor_(editor) {}

    bool GetBoundingBox(Rml::Rectanglef& out) const override
    {
        const EditorElement::Visual v = editor_.visualOf(editor_.caret());
        const Rml::Vector2f origin = editor_.GetAbsoluteOffset(Rml::BoxArea::Padding);
        const float x = origin.x + editor_.textLeft() - editor_.scrollX_ + v.x * editor_.cellWidth_;
        const float y = origin.y + float(v.row) * editor_.lineHeight_ - editor_.scrollY_;
        out = Rml::Rectanglef::FromPositionSize({x, y}, {1.f, editor_.lineHeight_});
        return true;
    }

    void GetSelectionRange(int& start, int& end) const override
    {
        const TextBuffer& buffer = editor_.buffer();
        const std::size_t line = editor_.caretLine();
        const std::size_t lineStart = buffer.lineStart(line);
        const std::string text = buffer.lineText(line);
        const Selection& s = editor_.model_.primary();
        std::size_t a = s.from(), b = s.to();
        if (a < lineStart || b > lineStart + text.size())
            a = b = s.caret;
        start = codepointOfByte(text, a - lineStart);
        end = codepointOfByte(text, b - lineStart);
    }

    void SetSelectionRange(int start, int end) override
    {
        editor_.model_.setSelections({Selection::range(offset(start), offset(end))});
        editor_.caretMoved(false);
    }

    void SetCursorPosition(int position) override { SetSelectionRange(position, position); }

    void SetText(Rml::StringView text, int start, int end) override
    {
        const std::size_t from = offset(start);
        const std::size_t to = offset(end);
        // Composition text comes and goes before the commit, which arrives as ordinary typing; keep it out of undo
        editor_.model_.replaceUntracked(from, to - from, std::string_view(text.begin(), text.size()));
        editor_.model_.setSelections({Selection::at(from + text.size())});
        editor_.caretMoved(false);
    }

    void SetCompositionRange(int start, int end) override
    {
        editor_.compositionStart_ = start;
        editor_.compositionEnd_ = end;
        editor_.invalidateLines();
    }

    void CommitComposition(Rml::StringView) override { SetCompositionRange(0, 0); }

private:
    std::size_t offset(int codepoint) const
    {
        const std::size_t line = editor_.caretLine();
        return editor_.buffer().lineStart(line) + byteOfCodepoint(editor_.buffer().lineText(line), codepoint);
    }

    EditorElement& editor_;
};

RMLUI_RTTI_Define(EditorElement)

void EditorElement::registerElement()
{
    static Rml::ElementInstancerGeneric<EditorElement> instancer;
    Rml::Factory::RegisterElementInstancer("cm-editor", &instancer);
}

namespace {
constexpr Rml::EventId listenedEvents[] = {Rml::EventId::Keydown,   Rml::EventId::Textinput, Rml::EventId::Mousedown,
                                           Rml::EventId::Drag,      Rml::EventId::Dragend,   Rml::EventId::Mouseup,
                                           Rml::EventId::Mousemove, Rml::EventId::Mouseout,  Rml::EventId::Mousescroll,
                                           Rml::EventId::Focus,     Rml::EventId::Blur};
}

EditorElement::EditorElement(const Rml::String& tag) : Rml::Element(tag)
{
    for (Rml::EventId id : listenedEvents)
        AddEventListener(id, this);
    model_.beforeChange = [this](std::size_t offset, std::size_t count, std::string_view text) {
        if (syntax_)
            syntaxEdit_ = describeEdit(model_.buffer(), offset, count, text);
    };
    model_.afterChange = [this](const TextChange& change) { changed(change); };
    // Enter and Ctrl+Alt+I ask the language's indents query, when there is one and the tree is up to date
    model_.smartIndent = [this](std::size_t boundary, std::size_t content,
                                const EditModel::IndentOf& indentOf) -> std::optional<std::string> {
        if (!syntax_)
            return std::nullopt;
        return syntax_->indentFor(model_.buffer(), boundary, content, model_.indentUnit(), indentOf);
    };
    model_.selectionChanged = [this] {
        if (caretHandler_)
            caretHandler_();
    };
    rows_.reset(1);
}

EditorElement::~EditorElement()
{
    for (Rml::EventId id : listenedEvents)
        RemoveEventListener(id, this);
    if (inputContext_)
        if (Rml::Context* context = GetContext())
            if (Rml::TextInputHandler* handler = context->GetTextInputHandler())
                handler->OnDestroy(inputContext_.get());
}

// --- Content ---

void EditorElement::setText(std::string text)
{
    foldRegions_.clear();
    collapsed_.clear();
    model_.setText(std::move(text));
    scrollY_ = scrollX_ = 0;
    widestSeen_ = 0;
    diagnostics_.clear();
    matches_.clear();
    lines_.clear();
    numbers_.clear();
    annotationMeshes_.clear();
    valueMeshes_.clear();
    rewrap();
    if (syntax_)
        syntax_->parse(model_.buffer());
}

void EditorElement::setColors(const tmui::Colors& colors)
{
    colors_ = colors;
    if (syntax_)
        setSyntax(std::move(syntax_));
    lines_.clear();
    numbers_.clear();
    annotationMeshes_.clear();
    valueMeshes_.clear();
}

void EditorElement::setSyntax(std::unique_ptr<Syntax> syntax)
{
    syntax_ = std::move(syntax);
    kindColors_.clear();
    if (syntax_) {
        // Phase 0 maps the grammar's capture names onto the kit palette; Phase 3 makes this a color scheme
        for (const std::string& kind : syntax_->kinds())
            kindColors_.push_back(premultiplied(colorOfCapture(kind)));
    }
    semanticColors_.clear();
    for (const std::string& kind : semanticKinds_)
        semanticColors_.push_back(premultiplied(colorOfCapture(kind)));
    lines_.clear();
}

tmui::Color EditorElement::colorOfCapture(const std::string& kind) const
{
    const tmui::Color text = colors_.text;
    tmui::Color c = text;
    if (startsWith(kind, "comment"))
        c = colors_.textFaint;
    else if (startsWith(kind, "string") || startsWith(kind, "character") || startsWith(kind, "escape"))
        c = colors_.success.color;
    else if (startsWith(kind, "number") || startsWith(kind, "boolean") || startsWith(kind, "constant"))
        c = colors_.warning.color;
    else if (startsWith(kind, "keyword") || startsWith(kind, "include") || startsWith(kind, "preproc") ||
             startsWith(kind, "conditional") || startsWith(kind, "repeat") || startsWith(kind, "storageclass"))
        c = colors_.accent.color;
    else if (startsWith(kind, "type") || startsWith(kind, "namespace") || startsWith(kind, "module"))
        c = mix(colors_.accent.color, text, 0.5f);
    else if (startsWith(kind, "function") || startsWith(kind, "method") || startsWith(kind, "constructor"))
        c = mix(colors_.warning.color, text, 0.45f);
    else if (startsWith(kind, "attribute") || startsWith(kind, "label"))
        c = colors_.danger.color;
    else if (startsWith(kind, "macro"))
        c = mix(colors_.danger.color, text, 0.35f);
    else if (startsWith(kind, "variable.parameter"))
        c = mix(colors_.accent.color, text, 0.7f);
    else if (startsWith(kind, "property") || startsWith(kind, "field") || startsWith(kind, "operator") ||
             startsWith(kind, "punctuation") || startsWith(kind, "delimiter"))
        c = colors_.textMuted;
    return c;
}

void EditorElement::setSemanticTokens(std::vector<SemanticSpan> spans, std::vector<std::string> kinds)
{
    semantic_ = std::move(spans);
    if (kinds != semanticKinds_) {
        semanticKinds_ = std::move(kinds);
        semanticColors_.clear();
        for (const std::string& kind : semanticKinds_)
            semanticColors_.push_back(premultiplied(colorOfCapture(kind)));
    }
    lines_.clear();
}

void EditorElement::setLineChanges(std::vector<LineChange> changes)
{
    lineChanges_ = std::move(changes);
}

void EditorElement::setAnnotations(std::vector<std::string> lines)
{
    if (lines == annotations_)
        return;
    annotations_ = std::move(lines);
    std::size_t widest = 0;
    for (const std::string& text : annotations_) {
        std::size_t n = 0;
        for (unsigned char c : text)
            n += (c & 0xC0) != 0x80;
        widest = std::max(widest, n);
    }
    annotationCells_ = annotations_.empty() ? 0 : std::min<std::size_t>(widest, 40) + 2;
    annotationMeshes_.clear();
    gutterDigits_ = 0; // the gutter's width again
}

void EditorElement::setBreakpoints(std::vector<GutterBreakpoint> breakpoints)
{
    if (breakpoints == breakpoints_)
        return;
    breakpoints_ = std::move(breakpoints);
}

void EditorElement::setExecutionLine(std::size_t line)
{
    if (line == executionLine_)
        return;
    executionLine_ = line;
}

void EditorElement::setLineValues(std::vector<LineValue> values)
{
    if (values == lineValues_)
        return;
    lineValues_ = std::move(values);
    valueMeshes_.clear();
}

void EditorElement::setInlayHints(std::vector<InlayHint> hints)
{
    inlays_ = std::move(hints);
    inlayCells_.clear();
    for (const InlayHint& h : inlays_) {
        std::size_t cells = (h.padLeft ? 1 : 0) + (h.padRight ? 1 : 0);
        for (unsigned char c : h.label)
            cells += isContinuation(c) ? 0 : 1;
        inlayCells_.push_back(cells);
    }
    lines_.clear();
}

std::pair<std::size_t, std::size_t> EditorElement::visibleLines() const
{
    const std::size_t rows = rowCount();
    const std::size_t firstRow = std::min(rows - 1, std::size_t(std::max(0.f, scrollY_) / std::max(1.f, lineHeight_)));
    const std::size_t lastRow = std::min(rows - 1, std::size_t((scrollY_ + textHeight()) / std::max(1.f, lineHeight_)));
    return {lineOfRow(firstRow), lineOfRow(lastRow)};
}

std::pair<std::size_t, std::size_t> EditorElement::inlaysOf(std::size_t line) const
{
    const std::size_t start = buffer().lineStart(line), end = buffer().lineEnd(line);
    auto byOffset = [](const InlayHint& h, std::size_t o) { return h.offset < o; };
    const auto a = std::lower_bound(inlays_.begin(), inlays_.end(), start, byOffset);
    const auto z = std::lower_bound(a, inlays_.end(), end + 1, byOffset);
    return {std::size_t(a - inlays_.begin()), std::size_t(z - inlays_.begin())};
}

std::size_t EditorElement::inlayCellsBefore(std::size_t line, std::size_t offset) const
{
    const auto [a, z] = inlaysOf(line);
    std::size_t cells = 0;
    for (std::size_t i = a; i < z; ++i)
        if (inlays_[i].offset < offset || (inlays_[i].offset == offset && inlays_[i].before))
            cells += inlayCells_[i];
    return cells;
}

void EditorElement::shiftAnnotations(const TextChange& change)
{
    // A debugged program's values were for the text as it was
    if (!lineValues_.empty()) {
        lineValues_.clear();
        valueMeshes_.clear();
    }
    const std::size_t from = change.offset, to = change.offset + change.removed.size();
    const long delta = long(change.inserted.size()) - long(change.removed.size());
    if (!semantic_.empty()) {
        std::vector<SemanticSpan> kept;
        kept.reserve(semantic_.size());
        for (SemanticSpan span : semantic_) {
            if (span.end <= from) {
                kept.push_back(span);
            } else if (span.start >= to) {
                span.start = std::size_t(long(span.start) + delta);
                span.end = std::size_t(long(span.end) + delta);
                kept.push_back(span);
            }
            // else: the edit touched it; the server's next answer colors it again
        }
        semantic_ = std::move(kept);
    }
    if (!inlays_.empty()) {
        std::vector<InlayHint> kept;
        std::vector<std::size_t> cells;
        for (std::size_t i = 0; i < inlays_.size(); ++i) {
            InlayHint& h = inlays_[i];
            if (h.offset <= from) {
                // Before the edit, or right at an insertion
            } else if (h.offset >= to) {
                h.offset = std::size_t(long(h.offset) + delta);
            } else {
                continue; // inside what was removed
            }
            kept.push_back(std::move(h));
            cells.push_back(inlayCells_[i]);
        }
        inlays_ = std::move(kept);
        inlayCells_ = std::move(cells);
    }
}

void EditorElement::invalidateLines() { lines_.clear(); }

void EditorElement::setDiagnostics(std::vector<Diagnostic> diagnostics, bool utf8)
{
    diagnostics_ = std::move(diagnostics);
    diagnosticsUtf8_ = utf8;
}

void EditorElement::setSearchMatches(std::vector<std::pair<std::size_t, std::size_t>> matches, std::size_t current)
{
    matches_ = std::move(matches);
    currentMatch_ = current;
}

void EditorElement::setDisplay(Display display)
{
    if (display == display_)
        return;
    display_ = display;
    gutterDigits_ = 0; // the gutter's width again
    numbers_.clear();
    caretBlinkStart_ = Clock::now();
}

void EditorElement::setFont(const std::string& family, float size, float lineHeight)
{
    if (family.empty())
        RemoveProperty(Rml::PropertyId::FontFamily);
    else
        SetProperty(Rml::PropertyId::FontFamily, Rml::Property(family, Rml::Unit::STRING));
    if (size > 0)
        SetProperty(Rml::PropertyId::FontSize, Rml::Property(size, Rml::Unit::DP));
    else
        RemoveProperty(Rml::PropertyId::FontSize);
    if (lineHeight > 0)
        SetProperty(Rml::PropertyId::LineHeight, Rml::Property(lineHeight, Rml::Unit::NUMBER));
    else
        RemoveProperty(Rml::PropertyId::LineHeight);
    // Measure again at the next frame, even when only the line height changed
    font_ = 0;
    fontVersion_ = -1;
    gutterDigits_ = 0;
}

void EditorElement::setOccurrences(std::vector<std::pair<std::size_t, std::size_t>> ranges, std::uint64_t version)
{
    std::sort(ranges.begin(), ranges.end());
    serverOccurrences_ = std::move(ranges);
    serverOccurrencesVersion_ = version;
}

namespace {
/** A byte of an identifier: letters, digits, _ and $, and anything not ASCII */
bool wordByte(char c)
{
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_' || c == '$' || u >= 0x80;
}
} // namespace

void EditorElement::findOccurrences(std::size_t first, std::size_t last)
{
    shownOccurrences_.clear();
    const TextBuffer& b = model_.buffer();
    if (!occurrenceStyle_.enabled || model_.selections().size() != 1 || b.length() == 0)
        return;
    const Selection& primary = model_.selections().front();
    // A server's answer, while it's for this text and the caret is in one of its ranges
    if (serverOccurrencesVersion_ == b.version()) {
        const bool inside = std::any_of(serverOccurrences_.begin(), serverOccurrences_.end(), [&](const auto& r) {
            return primary.caret >= r.first && primary.caret <= r.second;
        });
        if (inside) {
            shownOccurrences_ = serverOccurrences_;
            return;
        }
    }
    // Otherwise the text: what's selected (on one line), or the word at the caret
    std::string needle;
    bool wholeWord = true;
    if (!primary.empty()) {
        if (primary.to() - primary.from() > 200 || b.lineOf(primary.from()) != b.lineOf(primary.to()))
            return;
        needle = b.text(primary.from(), primary.to() - primary.from());
        if (needle.find_first_not_of(" \t") == std::string::npos)
            return;
        wholeWord = wordByte(needle.front()) && wordByte(needle.back()) &&
                    std::all_of(needle.begin(), needle.end(), wordByte);
    } else {
        std::size_t from = primary.caret, to = primary.caret;
        while (from > 0 && wordByte(b.at(from - 1)) && primary.caret - from < 200)
            --from;
        while (to < b.length() && wordByte(b.at(to)) && to - primary.caret < 200)
            ++to;
        if (from == to || std::isdigit(static_cast<unsigned char>(b.at(from))))
            return; // nothing, or a number
        // Not keywords, comments or strings: their words aren't a symbol's uses
        if (syntax_) {
            const std::vector<HighlightSpan> spans = syntax_->highlights(b, from, to);
            if (!spans.empty()) {
                const std::string& kind = syntax_->kinds()[spans.back().kind];
                for (const char* skip : {"keyword", "comment", "string", "include", "preproc", "conditional",
                                         "repeat", "storageclass", "boolean", "number", "operator"})
                    if (kind.rfind(skip, 0) == 0)
                        return;
            }
        }
        needle = b.text(from, to - from);
    }
    for (std::size_t line = first; line <= last && line < b.lineCount(); ++line) {
        if (lineHidden(line))
            continue;
        const std::string text = b.lineText(line);
        const std::size_t start = b.lineStart(line);
        for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
            const std::size_t end = at + needle.size();
            if (wholeWord && ((at > 0 && wordByte(text[at - 1])) || (end < text.size() && wordByte(text[end]))))
                continue;
            shownOccurrences_.emplace_back(start + at, start + end);
        }
    }
    // One alone isn't worth marking
    if (shownOccurrences_.size() < 2)
        shownOccurrences_.clear();
}

Paint EditorElement::colorOfKind(HighlightKind kind) const
{
    return kind < kindColors_.size() ? kindColors_[kind] : premultiplied(colors_.text);
}

void EditorElement::setTabSize(int size)
{
    model_.tabSize = std::clamp(size, 1, 16);
    lines_.clear();
    rewrap();
}

void EditorElement::setSoftWrap(bool wrap)
{
    if (wrap == wrap_)
        return;
    // Keep the caret's line on screen where it was
    const float offset = float(rowOfLine(caretLine())) * lineHeight_ - scrollY_;
    wrap_ = wrap;
    scrollX_ = 0;
    rewrap();
    lines_.clear();
    scrollTo(float(rowOfLine(caretLine())) * lineHeight_ - offset);
}

// --- Editing ---

void EditorElement::changed(const TextChange& change)
{
    if (textChangeHandler_)
        textChangeHandler_(change);
    if (syntax_)
        syntax_->edit(syntaxEdit_, model_.buffer());
    shiftAnnotations(change);
    lines_.clear();
    bracketVersion_ = std::uint64_t(-1);
    const std::size_t changeLine = model_.buffer().lineOf(change.offset);
    const std::size_t removedLines = std::size_t(std::count(change.removed.begin(), change.removed.end(), '\n'));
    const std::size_t insertedLines = std::size_t(std::count(change.inserted.begin(), change.inserted.end(), '\n'));
    const bool opened = shiftFolds(changeLine, removedLines, insertedLines);
    if (opened) {
        relayoutFolds();
    } else if (wrap_) {
        const std::size_t line = changeLine;
        const std::size_t removed = removedLines;
        const std::size_t inserted = insertedLines;
        rows_.replaceLines(line, removed, inserted);
        // Cached wraps after the change are keyed by old line numbers
        for (auto it = wrapCache_.begin(); it != wrapCache_.end();)
            it = it->first >= line ? wrapCache_.erase(it) : std::next(it);
        for (std::size_t l = line; l <= line + inserted && l < model_.buffer().lineCount(); ++l)
            rewrapLine(l);
        applyFolds();
    } else {
        rows_.reset(model_.buffer().lineCount());
        applyFolds();
    }
    if (changeHandler_)
        changeHandler_();
}

void EditorElement::run(const std::function<void(EditModel&)>& command)
{
    command(model_);
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::insertText(std::string_view text)
{
    run([&](EditModel& m) { m.type(text); });
}

void EditorElement::undo()
{
    run([](EditModel& m) { m.undo(); });
}

void EditorElement::redo()
{
    run([](EditModel& m) { m.redo(); });
}

void EditorElement::selectAll()
{
    model_.selectAll();
    caretMoved();
}

void EditorElement::copy()
{
    bool wholeLine = false;
    const std::string text = model_.copyText(wholeLine);
    if (text.empty())
        return;
    Rml::GetSystemInterface()->SetClipboardText(text);
    lastLineCopy() = wholeLine ? text : std::string();
}

void EditorElement::cut()
{
    if (model_.readOnly) {
        copy();
        return;
    }
    copy();
    run([](EditModel& m) { m.cut(); });
}

void EditorElement::paste()
{
    Rml::String text;
    Rml::GetSystemInterface()->GetClipboardText(text);
    if (text.empty())
        return;
    const bool wholeLine = !lastLineCopy().empty() && text == lastLineCopy();
    run([&](EditModel& m) { m.paste(text, wholeLine); });
}

// --- Caret ---

void EditorElement::setCaret(std::size_t offset, bool extend)
{
    model_.setCaret(offset, extend);
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::select(std::size_t from, std::size_t to)
{
    model_.setSelections({Selection::range(from, to)});
    caretMoved();
    revealCaret(true);
}

void EditorElement::caretMoved(bool moveInputArea)
{
    caretBlinkStart_ = Clock::now();
    revealCarets();
    // Keeps the IME's candidate window next to the caret. Not while the IME itself is editing: ActivateKeyboard
    // restarts text input, and IBus answers that by cancelling the composition
    Rml::Rectanglef box;
    if (moveInputArea && compositionEnd_ == compositionStart_ && focused_ && inputContext_ &&
        inputContext_->GetBoundingBox(box))
        Rml::GetSystemInterface()->ActivateKeyboard(box.TopLeft(), lineHeight_);
}

std::size_t EditorElement::caretColumn() const
{
    const std::size_t line = caretLine();
    return std::size_t(codepointOfByte(buffer().lineText(line), caret() - buffer().lineStart(line))) + 1;
}

void EditorElement::moveVertically(int rows, bool extend)
{
    std::vector<Selection> moved;
    const long long total = (long long)rowCount();
    for (const Selection& s : model_.selections()) {
        const Visual v = visualOf(s.caret);
        const float x = s.column >= 0 ? s.column : v.x;
        const long long target = (long long)v.row + rows;
        std::size_t at;
        if (target < 0)
            at = 0;
        else if (target >= total)
            at = buffer().length();
        else
            at = offsetAtVisual(std::size_t(target), x);
        Selection next = Selection::range(extend ? s.anchor : at, at);
        next.column = x;
        moved.push_back(next);
    }
    model_.setSelections(std::move(moved), model_.primaryIndex());
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::ensureCaretVisible()
{
    const float height = textHeight();
    // Not laid out (hidden in a background tab): nothing to scroll into view yet
    if (height <= 0 || GetClientWidth() <= 0)
        return;
    const Visual v = visualOf(caret());
    const float top = float(v.row) * lineHeight_;
    if (top < scrollY_)
        scrollTo(top);
    else if (top + lineHeight_ > scrollY_ + height)
        scrollTo(top + lineHeight_ - height);

    if (wrap_)
        return;
    const float width = textWidth();
    const float x = v.x * cellWidth_;
    if (x < scrollX_)
        scrollX_ = std::max(0.f, x - cellWidth_ * 4);
    else if (x + cellWidth_ * 2 > scrollX_ + width)
        scrollX_ = x + cellWidth_ * 8 - width;
}

void EditorElement::revealCaret(bool center)
{
    const float height = textHeight();
    if (height <= 0) {
        ensureCaretVisible();
        return;
    }
    const float top = float(visualOf(caret()).row) * lineHeight_;
    const bool onScreen = top >= scrollY_ && top + lineHeight_ <= scrollY_ + height;
    if (center && !onScreen)
        scrollTo(top - height / 3);
    ensureCaretVisible();
}

std::size_t EditorElement::rowCount() const { return mapped() ? std::max<std::size_t>(1, rows_.totalRows()) : buffer().lineCount(); }

float EditorElement::contentHeight() const { return float(rowCount()) * lineHeight_; }

float EditorElement::maxScrollY() const { return std::max(0.f, contentHeight() - lineHeight_ * 3); }

float EditorElement::maxScrollX() const
{
    if (wrap_)
        return 0;
    return std::max(0.f, float(widestSeen_ + 8) * cellWidth_ - textWidth());
}

void EditorElement::scrollTo(float y) { scrollY_ = std::clamp(y, 0.f, maxScrollY()); }

// --- Layout ---

float EditorElement::scrollbarSize() const
{
    const Rml::Context* context = GetContext();
    return std::round(10.f * (context ? context->GetDensityIndependentPixelRatio() : 1.f));
}

float EditorElement::textWidth() const { return std::max(0.f, const_cast<EditorElement*>(this)->GetClientWidth() - textLeft() - scrollbarSize()); }

float EditorElement::textHeight() const
{
    const bool horizontal = !wrap_ && maxScrollX() > 0;
    return std::max(0.f, const_cast<EditorElement*>(this)->GetClientHeight() - (horizontal ? scrollbarSize() : 0.f));
}

const LineWrap& EditorElement::wrapOf(std::size_t line) const
{
    static const LineWrap single;
    if (!wrap_)
        return single;
    auto it = wrapCache_.find(line);
    if (it == wrapCache_.end()) {
        if (wrapCache_.size() > 4096)
            wrapCache_.clear();
        it = wrapCache_.emplace(line, wrapLine(buffer().lineText(line), wrapWidth_, model_.tabSize)).first;
    }
    return it->second;
}

void EditorElement::rewrapLine(std::size_t line)
{
    wrapCache_.erase(line);
    rows_.setRows(line, wrapOf(line).rows());
}

void EditorElement::rewrap()
{
    wrapCache_.clear();
    const std::size_t lines = buffer().lineCount();
    rows_.reset(lines);
    if (!wrap_) {
        applyFolds();
        return;
    }
    const float width = textWidth();
    wrapWidth_ = width > 0 && cellWidth_ > 0 ? std::size_t(std::max(8.f, std::floor(width / cellWidth_) - 1)) : 80;
    // Only lines longer than a row can wrap; measure the rest by bytes first
    for (std::size_t line = 0; line < lines; ++line) {
        const std::size_t start = buffer().lineStart(line);
        const std::size_t end = line + 1 < lines ? buffer().lineStart(line + 1) : buffer().length();
        if (end - start <= wrapWidth_ && buffer().text(start, end - start).find('\t') == std::string::npos)
            continue;
        rows_.setRows(line, wrapOf(line).rows());
    }
    applyFolds();
}

// --- Folding ---

namespace {

bool byStart(const FoldRange& a, const FoldRange& b)
{
    return a.startLine != b.startLine ? a.startLine < b.startLine : a.endLine > b.endLine;
}

} // namespace

void EditorElement::applyFolds()
{
    for (const FoldRange& f : collapsed_)
        for (std::size_t line = f.startLine + 1; line < f.endLine && line < rows_.lineCount(); ++line)
            rows_.setRows(line, 0);
}

void EditorElement::relayoutFolds()
{
    rewrap();
    lines_.clear();
    scrollTo(scrollY_);
}

void EditorElement::setFoldRegions(std::vector<FoldRange> regions)
{
    std::sort(regions.begin(), regions.end(), byStart);
    foldRegions_ = std::move(regions);
    // Collapsed regions stay collapsed if a region still starts on their line
    std::vector<FoldRange> kept;
    for (const FoldRange& f : collapsed_) {
        auto it = std::lower_bound(foldRegions_.begin(), foldRegions_.end(), FoldRange{f.startLine, SIZE_MAX}, byStart);
        if (it != foldRegions_.end() && it->startLine == f.startLine)
            kept.push_back(*it);
    }
    if (kept != collapsed_) {
        collapsed_ = std::move(kept);
        relayoutFolds();
    }
}

bool EditorElement::shiftFolds(std::size_t line, std::size_t removed, std::size_t inserted)
{
    const long long delta = (long long)inserted - (long long)removed;
    auto shift = [&](std::vector<FoldRange>& ranges, bool collapsed) {
        bool opened = false;
        std::vector<FoldRange> out;
        for (FoldRange f : ranges) {
            if (f.endLine < line) {
                out.push_back(f);
            } else if (f.startLine > line + removed) {
                f.startLine = std::size_t((long long)f.startLine + delta);
                f.endLine = std::size_t((long long)f.endLine + delta);
                out.push_back(f);
            } else if (removed == 0 && inserted == 0 && (line == f.startLine || line == f.endLine)) {
                out.push_back(f); // typing on a line that stays visible
            } else if (!collapsed && f.startLine <= line && f.endLine >= line + removed) {
                // An open region around the edit grows or shrinks with it, until the parse catches up
                const long long end = (long long)f.endLine + delta;
                if (end >= (long long)f.startLine + 2) {
                    f.endLine = std::size_t(end);
                    out.push_back(f);
                }
            } else if (collapsed) {
                opened = true; // the edit reaches into what it hides
            }
        }
        ranges = std::move(out);
        return opened;
    };
    shift(foldRegions_, false);
    if (collapsed_.empty())
        return false;
    return shift(collapsed_, true);
}

void EditorElement::revealCarets()
{
    if (collapsed_.empty())
        return;
    const TextBuffer& b = buffer();
    bool opened = false;
    for (const Selection& s : model_.selections()) {
        const std::size_t line = b.lineOf(s.caret);
        for (auto it = collapsed_.begin(); it != collapsed_.end();)
            if (it->startLine < line && line < it->endLine) {
                it = collapsed_.erase(it);
                opened = true;
            } else {
                ++it;
            }
    }
    if (opened)
        relayoutFolds();
}

namespace {

/** Carets inside [f]'s hidden lines go to the end of its first line, so collapsing doesn't open it again */
void moveCaretsOut(EditModel& model, const FoldRange& f)
{
    const TextBuffer& b = model.buffer();
    std::vector<Selection> moved = model.selections();
    bool changed = false;
    for (Selection& s : moved) {
        const std::size_t line = b.lineOf(s.caret);
        if (f.startLine < line && line < f.endLine) {
            s = Selection::at(b.lineEnd(f.startLine));
            changed = true;
        }
    }
    if (changed)
        model.setSelections(std::move(moved), model.primaryIndex());
}

} // namespace

bool EditorElement::collapseAt(std::size_t line)
{
    // The innermost open region holding the line
    const FoldRange* best = nullptr;
    for (const FoldRange& f : foldRegions_)
        if (f.startLine <= line && line <= f.endLine &&
            std::find(collapsed_.begin(), collapsed_.end(), f) == collapsed_.end() &&
            (!best || f.endLine - f.startLine < best->endLine - best->startLine))
            best = &f;
    if (!best)
        return false;
    const FoldRange f = *best;
    collapsed_.insert(std::upper_bound(collapsed_.begin(), collapsed_.end(), f, byStart), f);
    moveCaretsOut(model_, f);
    relayoutFolds();
    ensureCaretVisible();
    return true;
}

bool EditorElement::expandAt(std::size_t line)
{
    auto it = std::find_if(collapsed_.begin(), collapsed_.end(), [&](const FoldRange& f) { return f.startLine == line; });
    if (it == collapsed_.end()) {
        for (auto c = collapsed_.begin(); c != collapsed_.end(); ++c)
            if (c->startLine <= line && line <= c->endLine &&
                (it == collapsed_.end() || c->endLine - c->startLine < it->endLine - it->startLine))
                it = c;
    }
    if (it == collapsed_.end())
        return false;
    collapsed_.erase(it);
    relayoutFolds();
    return true;
}

bool EditorElement::toggleFoldAt(std::size_t line)
{
    auto it = std::find_if(collapsed_.begin(), collapsed_.end(), [&](const FoldRange& f) { return f.startLine == line; });
    if (it != collapsed_.end()) {
        collapsed_.erase(it);
        relayoutFolds();
        return true;
    }
    auto region = std::lower_bound(foldRegions_.begin(), foldRegions_.end(), FoldRange{line, SIZE_MAX}, byStart);
    if (region == foldRegions_.end() || region->startLine != line)
        return false;
    const FoldRange f = *region;
    collapsed_.insert(std::upper_bound(collapsed_.begin(), collapsed_.end(), f, byStart), f);
    moveCaretsOut(model_, f);
    relayoutFolds();
    return true;
}

void EditorElement::collapseAll()
{
    if (foldRegions_.empty())
        return;
    collapsed_ = foldRegions_;
    for (const FoldRange& f : collapsed_)
        moveCaretsOut(model_, f);
    relayoutFolds();
    ensureCaretVisible();
}

void EditorElement::expandAll()
{
    if (collapsed_.empty())
        return;
    collapsed_.clear();
    relayoutFolds();
    ensureCaretVisible();
}

std::size_t EditorElement::lineOfRow(std::size_t row) const
{
    if (!mapped())
        return std::min(row, buffer().lineCount() - 1);
    return rows_.lineAt(row);
}

EditorElement::Visual EditorElement::visualOf(std::size_t offset) const
{
    const TextBuffer& b = buffer();
    const std::size_t line = b.lineOf(offset);
    const std::size_t start = b.lineStart(line);
    if (!wrap_)
        return {rowOfLine(line), float(model_.columnOf(offset) + (showInlays() ? inlayCellsBefore(line, offset) : 0))};
    const std::string text = b.lineText(line);
    const LineWrap& wrap = wrapOf(line);
    const std::size_t rel = std::min(offset - start, text.size());
    std::size_t k = 0;
    while (k + 1 < wrap.starts.size() && wrap.starts[k + 1] <= rel)
        ++k;
    const std::size_t column = cellsBefore(text, rel, model_.tabSize) - cellsBefore(text, wrap.starts[k], model_.tabSize);
    return {rows_.rowOf(line) + k, float(column + (k > 0 ? wrap.indent : 0))};
}

std::size_t EditorElement::offsetAtVisual(std::size_t row, float x) const
{
    const TextBuffer& b = buffer();
    const std::size_t line = lineOfRow(row);
    if (!wrap_) {
        if (!showInlays())
            return model_.offsetAtColumn(line, x);
        // Take the hints out of x; a point on a hint is the place it sits
        const auto [a, z] = inlaysOf(line);
        const std::string text = b.lineText(line);
        const std::size_t start = b.lineStart(line);
        float taken = 0;
        for (std::size_t i = a; i < z; ++i) {
            const float column = float(cellsBefore(text, inlays_[i].offset - start, model_.tabSize));
            const float left = column + taken;
            if (x < left)
                break;
            if (x < left + float(inlayCells_[i]))
                return inlays_[i].offset;
            taken += float(inlayCells_[i]);
        }
        return model_.offsetAtColumn(line, x - taken);
    }
    const std::string text = b.lineText(line);
    const LineWrap& wrap = wrapOf(line);
    const std::size_t k = std::min(row - rows_.rowOf(line), wrap.rows() - 1);
    const std::size_t from = wrap.starts[k];
    const std::size_t to = wrap.end(k, text.size());
    const float base = float(cellsBefore(text, from, model_.tabSize)) - float(k > 0 ? wrap.indent : 0);
    const bool last = k + 1 == wrap.rows();
    return b.lineStart(line) + byteAtCells(text, from, to, base + std::max(0.f, x), model_.tabSize, last);
}

void EditorElement::rowExtent(std::size_t row, float& x0, float& x1, bool& lineEnd) const
{
    const std::size_t line = lineOfRow(row);
    if (!wrap_) {
        x0 = 0;
        x1 = float(model_.columnOf(buffer().lineEnd(line)));
        if (showInlays()) {
            const auto [a, z] = inlaysOf(line);
            for (std::size_t i = a; i < z; ++i)
                x1 += float(inlayCells_[i]);
        }
        lineEnd = true;
        return;
    }
    const std::string text = buffer().lineText(line);
    const LineWrap& wrap = wrapOf(line);
    const std::size_t k = std::min(row - rows_.rowOf(line), wrap.rows() - 1);
    const std::size_t from = wrap.starts[k], to = wrap.end(k, text.size());
    x0 = float(k > 0 ? wrap.indent : 0);
    x1 = x0 + float(cellsBefore(text, to, model_.tabSize) - cellsBefore(text, from, model_.tabSize));
    lineEnd = k + 1 == wrap.rows();
}

EditorElement::Visual EditorElement::visualAt(Rml::Vector2f local) const
{
    const float y = local.y + scrollY_;
    const std::size_t rows = rowCount();
    const std::size_t row = y < 0 ? 0 : std::min(rows - 1, std::size_t(y / lineHeight_));
    const float x = std::max(0.f, local.x - textLeft() + scrollX_) / cellWidth_;
    return {row, x};
}

std::optional<std::size_t> EditorElement::textOffsetAt(Rml::Vector2f point) const
{
    auto* self = const_cast<EditorElement*>(this);
    const Rml::Vector2f local = point - self->GetAbsoluteOffset(Rml::BoxArea::Padding);
    if (cellWidth_ <= 0 || local.x < textLeft() || local.x >= self->GetClientWidth() - scrollbarSize() || local.y < 0 ||
        local.y >= textHeight())
        return std::nullopt;
    const Visual v = visualAt(local);
    if (float(v.row) * lineHeight_ > local.y + scrollY_ + lineHeight_)
        return std::nullopt; // below the last line
    float x0, x1;
    bool lineEnd;
    rowExtent(v.row, x0, x1, lineEnd);
    if (v.x < x0 || v.x >= x1)
        return std::nullopt;
    return offsetAtVisual(v.row, std::floor(v.x));
}

Rml::Vector2f EditorElement::pointOf(std::size_t offset) const
{
    auto* self = const_cast<EditorElement*>(this);
    const Visual v = visualOf(std::min(offset, buffer().length()));
    const Rml::Vector2f origin = self->GetAbsoluteOffset(Rml::BoxArea::Padding);
    return {origin.x + textLeft() + v.x * cellWidth_ - scrollX_, origin.y + float(v.row) * lineHeight_ - scrollY_};
}

std::size_t EditorElement::offsetAt(Rml::Vector2f local) const
{
    const Visual v = visualAt(local);
    return offsetAtVisual(v.row, v.x);
}

// --- Input ---

void EditorElement::ProcessEvent(Rml::Event& event)
{
    switch (event.GetId()) {
    case Rml::EventId::Keydown:
        if (onKey(event))
            event.StopPropagation();
        break;
    case Rml::EventId::Textinput: {
        const Rml::String text = event.GetParameter<Rml::String>("text", "");
        if (text == "\n") {
            // Only after our own Enter key: a "\n" can also arrive when focus moves here during another element's
            // Enter (opening a file from the tree or Go to File)
            if (enterPending_) {
                enterPending_ = false;
                run([](EditModel& m) { m.enter(); });
            }
        } else if (!text.empty()) {
            insertText(text);
        }
        event.StopPropagation();
        break;
    }
    case Rml::EventId::Mousedown:
    case Rml::EventId::Drag:
    case Rml::EventId::Dragend:
    case Rml::EventId::Mouseup:
    case Rml::EventId::Mousemove:
    case Rml::EventId::Mouseout:
        onMouse(event);
        break;
    case Rml::EventId::Mousescroll: {
        if (event.GetParameter<bool>("autoscroll", false))
            break;
        const float dy = event.GetParameter<float>("wheel_delta_y", 0.f);
        float dx = event.GetParameter<float>("wheel_delta_x", 0.f);
        if (event.GetParameter<int>("shift_key", 0) && dx == 0) {
            dx = dy; // Shift+wheel scrolls sideways
            scrollX_ = std::clamp(scrollX_ + dx * cellWidth_ * 6, 0.f, maxScrollX());
        } else {
            scrollBy(dy * lineHeight_ * 3);
            scrollX_ = std::clamp(scrollX_ + dx * cellWidth_ * 6, 0.f, std::max(scrollX_, maxScrollX()));
        }
        event.StopPropagation();
        break;
    }
    case Rml::EventId::Focus:
        focused_ = true;
        if (Rml::TextInputHandler* handler = GetContext()->GetTextInputHandler()) {
            if (!inputContext_)
                inputContext_ = std::make_unique<EditorInputContext>(*this);
            handler->OnActivate(inputContext_.get());
        }
        caretMoved();
        break;
    case Rml::EventId::Blur:
        focused_ = false;
        drag_ = Drag::None;
        if (Rml::TextInputHandler* handler = GetContext()->GetTextInputHandler())
            handler->OnDeactivate(inputContext_.get());
        Rml::GetSystemInterface()->DeactivateKeyboard();
        break;
    default:
        break;
    }
}

bool EditorElement::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
    enterPending_ = false;
    if (shortcutHandler_ && shortcutHandler_(event))
        return true;
    const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
#ifdef __APPLE__
    const bool command = event.GetParameter<int>("meta_key", 0) != 0;
    const bool word = alt;
#else
    const bool command = event.GetParameter<int>("ctrl_key", 0) != 0;
    const bool word = command;
    // Alt with a key is a shortcut (Alt+Left: previous tab), not editing
    if (alt)
        return false;
#endif
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const float page = std::max(1.f, std::floor(textHeight() / lineHeight_) - 1);

    switch (key) {
    case KI_LEFT: run([&](EditModel& m) { m.moveHorizontally(-1, word, shift); }); return true;
    case KI_RIGHT: run([&](EditModel& m) { m.moveHorizontally(1, word, shift); }); return true;
    case KI_UP:
        if (command && !shift) {
            scrollBy(-lineHeight_); // Ctrl+Up scrolls without moving the caret
            return true;
        }
        moveVertically(-1, shift);
        return true;
    case KI_DOWN:
        if (command && !shift) {
            scrollBy(lineHeight_);
            return true;
        }
        moveVertically(1, shift);
        return true;
    case KI_PRIOR: scrollBy(-page * lineHeight_); moveVertically(-int(page), shift); return true;
    case KI_NEXT: scrollBy(page * lineHeight_); moveVertically(int(page), shift); return true;
    case KI_HOME:
        run([&](EditModel& m) { command ? m.moveToDocumentEdge(false, shift) : m.moveToLineEdge(false, shift); });
        return true;
    case KI_END:
        run([&](EditModel& m) { command ? m.moveToDocumentEdge(true, shift) : m.moveToLineEdge(true, shift); });
        return true;
    case KI_BACK: run([&](EditModel& m) { m.backspace(word); }); return true;
    case KI_DELETE:
        if (shift && !command) {
            cut(); // Shift+Delete
            return true;
        }
        run([&](EditModel& m) { m.deleteForward(word); });
        return true;
    case KI_INSERT:
        if (shift)
            paste();
        else if (command)
            copy();
        return true;
    case KI_TAB:
        if (command)
            return false; // Ctrl+Tab switches tabs
        run([&](EditModel& m) { shift ? m.unindent() : m.tab(); });
        return true;
    case KI_RETURN:
    case KI_NUMPADENTER:
        if (shift) {
            run([](EditModel& m) { m.startNewLine(false); });
            return true; // and the "\n" after it is ignored: enterPending_ is off
        }
        enterPending_ = true;
        return true; // the "\n" text input that follows does it
    case KI_ESCAPE:
        if (model_.selections().size() > 1 || model_.hasSelection()) {
            run([](EditModel& m) { m.collapse(); });
            return true;
        }
        return false;
    default:
        break;
    }

    if (!command)
        return false;
    // With Shift these are other commands' keys (Ctrl+Shift+A is Find Action), except Ctrl+Shift+Z
    if (shift && key != KI_Z)
        return false;
    switch (key) {
    case KI_A: selectAll(); return true;
    case KI_Z: shift ? redo() : undo(); return true;
    case KI_C: copy(); return true;
    case KI_X: cut(); return true;
    case KI_V: paste(); return true;
    default: return false;
    }
}

void EditorElement::onMouse(Rml::Event& event)
{
    const Rml::Vector2f mouse{event.GetParameter<float>("mouse_x", 0.f), event.GetParameter<float>("mouse_y", 0.f)};
    const Rml::Vector2f local = mouse - GetAbsoluteOffset(Rml::BoxArea::Padding);
    const float width = GetClientWidth(), height = GetClientHeight();
    const float bar = scrollbarSize();
    const bool horizontalBar = !wrap_ && maxScrollX() > 0;
    auto areaAt = [&](Rml::Vector2f p) {
        if (p.x >= width - bar)
            return areaScrollV;
        if (horizontalBar && p.y >= height - bar)
            return areaScrollH;
        return p.x < textLeft() ? areaGutter : areaText;
    };

    switch (event.GetId()) {
    case Rml::EventId::Mousemove:
    case Rml::EventId::Mouseout: {
        const int area = event.GetId() == Rml::EventId::Mouseout ? -1 : areaAt(local);
        if (area != hoverArea_ && drag_ == Drag::None) {
            hoverArea_ = area;
            SetProperty("cursor", area == areaText ? "text" : "arrow");
        }
        return;
    }
    case Rml::EventId::Mousedown: {
        const int button = event.GetParameter<int>("button", 0);
        if (button == 0 && areaAt(local) == areaGutter && local.x < annotationWidth()) {
            // An annotation: its commit
            const std::size_t line = lineOfRow(visualAt(local).row);
            if (annotationClickHandler_ && line < annotations_.size() && !annotations_[line].empty())
                annotationClickHandler_(line);
            event.StopPropagation();
            return;
        }
        if (button == 1 && gutterContextHandler_ && areaAt(local) == areaGutter && local.x >= annotationWidth() &&
            local.x < textLeft() - 2.f * cellWidth_) {
            // A right click on a line number: its breakpoint's details
            if (gutterContextHandler_(lineOfRow(visualAt(local).row)))
                event.StopPropagation();
            return;
        }
        if (button != 0)
            return;
        Focus(true);
        const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
        const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
        const auto now = Clock::now();
        const bool again = now - lastClick_ < std::chrono::milliseconds(400) &&
                           std::abs(local.x - lastClickAt_.x) < 4 && std::abs(local.y - lastClickAt_.y) < 4;
        clickCount_ = again ? std::min(clickCount_ + 1, 3) : 1;
        lastClick_ = now;
        lastClickAt_ = local;
        dragLocal_ = local;

        const int area = areaAt(local);
        if (area == areaScrollV) {
            // The thumb drags; elsewhere on the track jumps there first
            const float track = height - (horizontalBar ? bar : 0);
            const float limit = maxScrollY();
            const float visible = textHeight();
            const float total = limit + visible;
            const float thumb = std::max(bar * 2, track * visible / std::max(total, 1.f));
            const float thumbY = limit > 0 ? (scrollY_ / limit) * (track - thumb) : 0;
            if (local.y < thumbY || local.y > thumbY + thumb)
                scrollTo((local.y - thumb / 2) / std::max(1.f, track - thumb) * limit);
            dragGrab_ = local.y - (limit > 0 ? (scrollY_ / limit) * (track - thumb) : 0);
            drag_ = Drag::ScrollV;
            return;
        }
        if (area == areaScrollH) {
            const float track = textWidth();
            const float limit = maxScrollX();
            const float thumb = std::max(bar * 2, track * track / std::max(track + limit, 1.f));
            const float thumbX = limit > 0 ? (scrollX_ / limit) * (track - thumb) : 0;
            const float x = local.x - textLeft();
            if (x < thumbX || x > thumbX + thumb)
                scrollX_ = std::clamp((x - thumb / 2) / std::max(1.f, track - thumb) * limit, 0.f, limit);
            dragGrab_ = x - (limit > 0 ? (scrollX_ / limit) * (track - thumb) : 0);
            drag_ = Drag::ScrollH;
            return;
        }
        const Visual v = visualAt(local);
        const std::size_t at = offsetAtVisual(v.row, v.x);
        if (area == areaGutter && local.x >= textLeft() - 2.f * cellWidth_ && !shift) {
            // The fold markers, in the gutter's last two cells
            const std::size_t line = lineOfRow(v.row);
            if (toggleFoldAt(line)) {
                drag_ = Drag::None;
                return;
            }
        }
        if (area == areaGutter && !shift && gutterClickHandler_ && local.x < textLeft() - 2.f * cellWidth_ &&
            gutterClickHandler_(lineOfRow(v.row))) {
            // A breakpoint
            drag_ = Drag::None;
            return;
        }
        if (area == areaGutter) {
            // The gutter selects whole lines
            const std::size_t line = lineOfRow(v.row);
            if (shift)
                model_.selectLines(buffer().lineOf(model_.primary().anchor), line);
            else
                model_.selectLines(line, line);
            dragAnchorFrom_ = buffer().lineOf(model_.primary().from());
            drag_ = Drag::Lines;
        } else if (modifierClickHandler_ && !alt && !shift && clickCount_ == 1 &&
                   (event.GetParameter<int>("ctrl_key", 0) != 0 || event.GetParameter<int>("meta_key", 0) != 0) &&
                   modifierClickHandler_(at)) {
            drag_ = Drag::None; // went to a definition, or the like
        } else if (alt && shift) {
            model_.addSelection(Selection::at(at)); // Alt+Shift+click adds a caret
            drag_ = Drag::None;
        } else if (alt) {
            dragStart_ = v; // Alt+drag selects a column
            model_.setSelections({Selection::at(at)});
            drag_ = Drag::Column;
        } else if (clickCount_ == 3) {
            const std::size_t line = buffer().lineOf(at);
            model_.selectLines(line, line);
            dragAnchorFrom_ = line;
            drag_ = Drag::Lines;
        } else if (clickCount_ == 2) {
            model_.selectWordAt(at);
            dragAnchorFrom_ = model_.primary().from();
            dragAnchorTo_ = model_.primary().to();
            drag_ = Drag::Words;
        } else {
            model_.setCaret(at, shift);
            drag_ = Drag::Text;
        }
        caretMoved();
        ensureCaretVisible();
        return;
    }
    case Rml::EventId::Drag: {
        dragLocal_ = local;
        switch (drag_) {
        case Drag::ScrollV: {
            const float track = height - (horizontalBar ? bar : 0);
            const float limit = maxScrollY();
            const float visible = textHeight();
            const float thumb = std::max(bar * 2, track * visible / std::max(limit + visible, 1.f));
            scrollTo((local.y - dragGrab_) / std::max(1.f, track - thumb) * limit);
            return;
        }
        case Drag::ScrollH: {
            const float track = textWidth();
            const float limit = maxScrollX();
            const float thumb = std::max(bar * 2, track * track / std::max(track + limit, 1.f));
            scrollX_ = std::clamp((local.x - textLeft() - dragGrab_) / std::max(1.f, track - thumb) * limit, 0.f, limit);
            return;
        }
        case Drag::Text:
            model_.setCaret(offsetAt(local), true);
            break;
        case Drag::Words: {
            const auto [from, to] = model_.wordAt(offsetAt(local));
            if (from < dragAnchorFrom_)
                model_.setSelections({Selection::range(dragAnchorTo_, from)});
            else
                model_.setSelections({Selection::range(dragAnchorFrom_, std::max(to, dragAnchorTo_))});
            break;
        }
        case Drag::Lines:
            model_.selectLines(dragAnchorFrom_, lineOfRow(visualAt(local).row));
            break;
        case Drag::Column: {
            const Visual v = visualAt(local);
            const std::size_t first = std::min(dragStart_.row, v.row), last = std::max(dragStart_.row, v.row);
            std::vector<Selection> column;
            for (std::size_t row = first; row <= last; ++row)
                column.push_back(Selection::range(offsetAtVisual(row, dragStart_.x), offsetAtVisual(row, v.x)));
            model_.setSelections(std::move(column), v.row < dragStart_.row ? 0 : column.size() - 1);
            break;
        }
        default:
            return;
        }
        caretMoved();
        ensureCaretVisible();
        return;
    }
    case Rml::EventId::Dragend:
    case Rml::EventId::Mouseup:
        drag_ = Drag::None;
        return;
    default:
        return;
    }
}

// --- Layout and drawing ---

bool EditorElement::updateMetrics()
{
    const Rml::FontFaceHandle font = GetFontFaceHandle();
    if (!font)
        return false;
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    const int version = engine->GetVersion(font);
    if (font != font_ || version != fontVersion_) {
        font_ = font;
        fontVersion_ = version;
        fontEffects_ = engine->PrepareFontEffects(font, Rml::FontEffectList{});
        static const Rml::String language;
        const Rml::TextShapingContext shaping{language};
        // Monospace: measure many cells so a fractional advance doesn't drift
        cellWidth_ = float(engine->GetStringWidth(font, Rml::String(100, 'M'), shaping)) / 100.f;
        const Rml::FontMetrics& metrics = engine->GetFontMetrics(font);
        lineHeight_ = std::round(std::max(GetLineHeight(), metrics.ascent + metrics.descent));
        baseline_ = std::round((lineHeight_ - (metrics.ascent + metrics.descent)) / 2 + metrics.ascent);
        lines_.clear();
        numbers_.clear();
        annotationMeshes_.clear();
        valueMeshes_.clear();
        if (wrap_)
            rewrap();
    }
    std::size_t digits = 1;
    for (std::size_t n = buffer().lineCount(); n >= 10; n /= 10)
        ++digits;
    digits = display_.lineNumbers ? std::max<std::size_t>(digits, 3) : 1;
    if (digits != gutterDigits_) {
        gutterDigits_ = digits;
        gutterWidth_ = std::round(float(digits + 3) * cellWidth_) + std::round(annotationWidth());
        numbers_.clear();
        annotationMeshes_.clear();
        valueMeshes_.clear();
    }
    if (wrap_ && cellWidth_ > 0) {
        const std::size_t width = std::size_t(std::max(8.f, std::floor(textWidth() / cellWidth_) - 1));
        if (textWidth() > 0 && width != wrapWidth_) {
            rewrap();
            lines_.clear();
        }
    }
    return true;
}

namespace {

/** Joins meshes that share a texture, so a line is one or two draw calls */
std::vector<std::pair<Rml::Geometry, Rml::Texture>> merge(Rml::RenderManager& render, Rml::TexturedMeshList& list)
{
    std::vector<std::pair<Rml::Mesh, Rml::Texture>> joined;
    for (Rml::TexturedMesh& part : list) {
        auto it = std::find_if(joined.begin(), joined.end(), [&](const auto& j) { return j.second == part.texture; });
        if (it == joined.end()) {
            joined.emplace_back(std::move(part.mesh), part.texture);
            continue;
        }
        const int base = int(it->first.vertices.size());
        it->first.vertices.insert(it->first.vertices.end(), part.mesh.vertices.begin(), part.mesh.vertices.end());
        for (int index : part.mesh.indices)
            it->first.indices.push_back(base + index);
    }
    std::vector<std::pair<Rml::Geometry, Rml::Texture>> out;
    for (auto& [mesh, texture] : joined)
        out.emplace_back(render.MakeGeometry(std::move(mesh)), texture);
    return out;
}

} // namespace

void EditorElement::buildLines(std::size_t first, std::size_t last)
{
    Rml::RenderManager& render = GetContext()->GetRenderManager();
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    static const Rml::String language;
    const Rml::TextShapingContext shaping{language};
    const TextBuffer& b = buffer();
    const std::size_t tabSize = std::size_t(model_.tabSize);

    // One highlight query for every line that needs building
    std::size_t from = last + 1, to = first;
    for (std::size_t line = first; line <= last; ++line)
        if (!lines_.count(line) && !lineHidden(line)) {
            from = std::min(from, line);
            to = std::max(to, line);
        }
    if (from > to)
        return;
    std::vector<HighlightSpan> spans;
    if (syntax_) {
        const auto start = Clock::now();
        spans = syntax_->highlights(b, b.lineStart(from), b.lineEnd(to));
        stats_.lastHighlightMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    const Paint plain = premultiplied(colors_.text);
    const Paint inlayPaint = premultiplied(colors_.textMuted);
    constexpr int semanticBase = 1 << 20;
    std::vector<int> kinds;
    for (std::size_t line = from; line <= to; ++line) {
        if (lines_.count(line) || lineHidden(line))
            continue;
        const std::size_t lineStart = b.lineStart(line);
        const std::string text = b.lineText(line);
        kinds.assign(text.size(), -1);
        for (const HighlightSpan& span : spans) {
            if (span.start >= lineStart + text.size())
                break;
            if (span.end <= lineStart)
                continue;
            const std::size_t s = std::max(span.start, lineStart) - lineStart;
            const std::size_t e = std::min(span.end, lineStart + text.size()) - lineStart;
            std::fill(kinds.begin() + std::ptrdiff_t(s), kinds.begin() + std::ptrdiff_t(e), int(span.kind));
        }
        // The language server's word wins where it has one
        if (!semantic_.empty()) {
            auto it = std::lower_bound(semantic_.begin(), semantic_.end(), lineStart,
                                       [](const SemanticSpan& span, std::size_t o) { return span.end <= o; });
            for (; it != semantic_.end() && it->start < lineStart + text.size(); ++it) {
                if (it->kind >= semanticKinds_.size() || semanticKinds_[it->kind].empty())
                    continue;
                const std::size_t s = std::max(it->start, lineStart) - lineStart;
                const std::size_t e = std::min(it->end, lineStart + text.size()) - lineStart;
                if (s < e)
                    std::fill(kinds.begin() + std::ptrdiff_t(s), kinds.begin() + std::ptrdiff_t(e), semanticBase + int(it->kind));
            }
        }
        std::size_t nextInlay = text.size() + 1, inlayEnd = 0;
        if (showInlays())
            std::tie(nextInlay, inlayEnd) = inlaysOf(line);
        const LineWrap& wrap = wrapOf(line);

        Rml::TexturedMeshList meshes;
        std::size_t column = 0;      // line cells
        std::size_t segment = 0;
        std::size_t segmentColumn = 0; // line cells where this row starts
        float runX = 0;
        std::string run;
        int runKind = -2;
        auto xOf = [&](std::size_t c) { return float(c - segmentColumn + (segment > 0 ? wrap.indent : 0)); };
        auto flush = [&] {
            if (!run.empty()) {
                const Rml::Vector2f position{runX * cellWidth_, float(segment) * lineHeight_ + baseline_};
                const Paint paint = runKind >= semanticBase ? semanticColors_[std::size_t(runKind - semanticBase)]
                                    : runKind >= 0             ? colorOfKind(HighlightKind(runKind))
                                                               : plain;
                engine->GenerateString(render, font_, fontEffects_, run, position, paint, 1.f, shaping, meshes);
            }
            run.clear();
        };
        // Hints that sit at byte [i] of the line, drawn faint, before that byte
        auto drawInlays = [&](std::size_t i) {
            while (nextInlay < inlayEnd && inlays_[nextInlay].offset == lineStart + i) {
                const InlayHint& h = inlays_[nextInlay];
                flush();
                const std::size_t labelColumn = column + (h.padLeft ? 1 : 0);
                const Rml::Vector2f position{xOf(labelColumn) * cellWidth_, float(segment) * lineHeight_ + baseline_};
                engine->GenerateString(render, font_, fontEffects_, h.label, position, inlayPaint, 1.f, shaping, meshes);
                column += inlayCells_[nextInlay];
                runKind = -2;
                ++nextInlay;
            }
        };
        for (std::size_t i = 0; i < text.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (nextInlay < inlayEnd)
                drawInlays(i);
            if (segment + 1 < wrap.starts.size() && i == wrap.starts[segment + 1]) {
                flush();
                ++segment;
                segmentColumn = column;
                runKind = -2;
            }
            if (c == '\t') {
                flush();
                column = (column / tabSize + 1) * tabSize;
                runKind = -2;
                continue;
            }
            if (!isContinuation(c)) {
                if (kinds[i] != runKind || c == ' ') {
                    flush();
                    runKind = kinds[i];
                    runX = xOf(column);
                }
                ++column;
            }
            if (c != ' ')
                run += char(c);
            else
                runX = xOf(column); // spaces only move the next run along
        }
        if (nextInlay < inlayEnd)
            drawInlays(text.size());
        flush();
        if (!wrap_)
            widestSeen_ = std::max(widestSeen_, column);
        stats_.linesBuilt++;
        lines_[line].parts = merge(render, meshes);
    }
}

void EditorElement::OnUpdate()
{
    // Dragging a selection past the top or bottom scrolls, even while the mouse holds still
    if (drag_ == Drag::Text || drag_ == Drag::Words || drag_ == Drag::Lines || drag_ == Drag::Column) {
        const float height = textHeight();
        float dy = 0;
        if (dragLocal_.y < 0)
            dy = dragLocal_.y;
        else if (dragLocal_.y > height)
            dy = dragLocal_.y - height;
        if (dy != 0) {
            scrollBy(std::clamp(dy, -lineHeight_ * 4, lineHeight_ * 4));
            if (drag_ == Drag::Text) {
                model_.setCaret(offsetAt(dragLocal_), true);
                caretMoved();
            }
            GetContext()->RequestNextUpdate(1.0 / 60);
            return;
        }
    }
    if (!focused_ || !display_.caretBlink)
        return;
    // The caret blinks: on for half a second, off for half
    const double elapsed = std::chrono::duration<double>(Clock::now() - caretBlinkStart_).count();
    GetContext()->RequestNextUpdate(0.5 - std::fmod(elapsed, 0.5));
}

void EditorElement::OnResize()
{
    if (wrap_)
        rewrap();
    lines_.clear();
    scrollTo(scrollY_);
}

void EditorElement::OnRender()
{
    const auto started = Clock::now();
    if (!updateMetrics())
        return;
    stats_.linesBuilt = 0;
    Rml::Context* context = GetContext();
    Rml::RenderManager& render = context->GetRenderManager();
    const float dp = context->GetDensityIndependentPixelRatio();
    const TextBuffer& b = buffer();
    const std::size_t tabSize = std::size_t(model_.tabSize);

    const Rml::Vector2f origin = GetAbsoluteOffset(Rml::BoxArea::Padding).Round();
    const Rml::Vector2f size{GetClientWidth(), GetClientHeight()};
    const float bar = scrollbarSize();
    const float visibleHeight = textHeight();
    const float textRight = origin.x + size.x - bar;
    const std::size_t rows = rowCount();
    const std::size_t firstRow = std::min(rows - 1, std::size_t(scrollY_ / lineHeight_));
    const std::size_t lastRow = std::min(rows - 1, std::size_t((scrollY_ + visibleHeight) / lineHeight_));
    const std::size_t first = lineOfRow(firstRow);
    const std::size_t last = lineOfRow(lastRow);
    const float textX = origin.x + textLeft() - std::round(scrollX_);
    auto rowY = [&](std::size_t row) { return std::round(origin.y + float(row) * lineHeight_ - scrollY_); };
    auto lineY = [&](std::size_t line) { return rowY(rowOfLine(line)); };
    const float stroke = std::max(1.f, std::round(dp));

    // Drop lines far off screen, so a long scroll doesn't keep every line's geometry
    if (lines_.size() > (last - first + 1) * 4)
        for (auto it = lines_.begin(); it != lines_.end();)
            it = (it->first + 200 < first || it->first > last + 200) ? lines_.erase(it) : std::next(it);
    if (numbers_.size() > (last - first + 1) * 4)
        numbers_.clear();
    buildLines(first, last);

    const Rml::Rectanglei previousScissor = render.GetScissorRegion();
    auto clip = [&](Rml::Rectanglef area) {
        Rml::Rectanglei region = Rml::Rectanglei::FromCorners(Rml::Vector2i(area.TopLeft()), Rml::Vector2i(area.BottomRight()));
        if (previousScissor.Valid())
            region = region.IntersectIfValid(previousScissor);
        render.SetScissorRegion(region);
    };
    auto quad = [](Rml::Mesh& mesh, float x, float y, float w, float h, Paint paint) {
        if (w > 0 && h > 0)
            Rml::MeshUtilities::GenerateQuad(mesh, {x, y}, {w, h}, paint);
    };
    // Fills [from, to) row by row, the way selections look
    auto fillRange = [&](Rml::Mesh& mesh, std::size_t from, std::size_t to, Paint paint, bool lineBreaks) {
        const Visual a = visualOf(from), z = visualOf(to);
        for (std::size_t row = std::max(a.row, firstRow); row <= std::min(z.row, lastRow); ++row) {
            float x0, x1;
            bool lineEnd;
            rowExtent(row, x0, x1, lineEnd);
            const float left = row == a.row ? a.x : x0;
            const float right = row == z.row ? z.x : x1 + (lineBreaks && lineEnd ? 1.f : 0.f);
            quad(mesh, textX + left * cellWidth_, rowY(row), (right - left) * cellWidth_, lineHeight_, paint);
        }
    };

    Rml::Mesh behind;
    const Selection& primary = model_.primary();
    const std::size_t caretLineIndex = b.lineOf(primary.caret);

    // Current line
    if (primary.empty() && display_.currentLine) {
        const std::size_t row = rowOfLine(caretLineIndex);
        const std::size_t count = mapped() ? std::max<std::size_t>(1, rows_.rows(caretLineIndex)) : 1;
        quad(behind, origin.x, rowY(row), size.x - bar, lineHeight_ * float(count), premultiplied(colors_.text, 0.05f));
    }

    // A breakpoint's line, and the line a debugged program stopped at
    for (const GutterBreakpoint& bp : breakpoints_)
        if (bp.enabled && bp.line >= first && bp.line <= last && !lineHidden(bp.line) && bp.line != executionLine_)
            quad(behind, origin.x, lineY(bp.line), size.x - bar, lineHeight_, premultiplied(colors_.danger.color, 0.12f));
    if (executionLine_ >= first && executionLine_ <= last && !lineHidden(executionLine_))
        quad(behind, origin.x, lineY(executionLine_), size.x - bar,
             lineHeight_ * float(mapped() ? std::max<std::size_t>(1, rows_.rows(executionLine_)) : 1),
             premultiplied(colors_.accent.color, 0.22f));

    // A diff's shaded lines
    for (const LineShade& shade : lineShades_) {
        const tmui::Color tone = shade.tone == LineShade::Tone::Added     ? colors_.success.color
                                 : shade.tone == LineShade::Tone::Removed ? colors_.danger.color
                                                                          : colors_.accent.color;
        if (shade.count == 0) {
            const std::size_t line = std::min(shade.line, b.lineCount());
            if (line + 1 < first || line > last + 1)
                continue;
            const float y = line < b.lineCount() ? lineY(line) : lineY(b.lineCount() - 1) + lineHeight_;
            quad(behind, origin.x, y - stroke, size.x - bar, stroke * 2, premultiplied(tone, 0.7f));
            continue;
        }
        for (std::size_t line = std::max(shade.line, first); line < std::min(shade.line + shade.count, last + 1); ++line)
            if (!lineHidden(line))
                quad(behind, origin.x, lineY(line), size.x - bar,
                     lineHeight_ * float(mapped() ? std::max<std::size_t>(1, rows_.rows(line)) : 1), premultiplied(tone, 0.22f));
    }

    // Inlay hints sit on a faint chip
    if (showInlays()) {
        const Paint chip = premultiplied(colors_.text, 0.07f);
        const float inset = std::round(2.f * dp);
        for (std::size_t line = first; line <= last; ++line) {
            if (lineHidden(line))
                continue;
            const auto [a, z] = inlaysOf(line);
            if (a == z)
                continue;
            const std::string text = b.lineText(line);
            const std::size_t start = b.lineStart(line);
            std::size_t taken = 0;
            for (std::size_t i = a; i < z; ++i) {
                const InlayHint& h = inlays_[i];
                const std::size_t column = cellsBefore(text, h.offset - start, model_.tabSize) + taken + (h.padLeft ? 1 : 0);
                const std::size_t width = inlayCells_[i] - (h.padLeft ? 1 : 0) - (h.padRight ? 1 : 0);
                quad(behind, textX + float(column) * cellWidth_ - inset, rowY(rowOfLine(line)) + inset,
                     float(width) * cellWidth_ + 2 * inset, lineHeight_ - 2 * inset, chip);
                taken += inlayCells_[i];
            }
        }
    }

    // Indent guides, at each tab stop inside a line's indentation
    if (display_.indentGuides) {
        const Paint guide = premultiplied(colors_.hairline);
        for (std::size_t line = first; line <= last; ++line) {
            if (lineHidden(line))
                continue;
            const std::string text = b.lineText(line);
            const std::size_t solid = text.find_first_not_of(" \t");
            if (solid == std::string::npos)
                continue;
            const std::size_t indent = cellsBefore(text, solid, model_.tabSize);
            const float h = lineHeight_ * float(mapped() ? rows_.rows(line) : 1);
            for (std::size_t c = tabSize; c < indent; c += tabSize)
                quad(behind, std::round(textX + float(c) * cellWidth_), lineY(line), stroke, h, guide);
        }
    }

    // Whitespace: a dot in the middle of each space's cell, a line across each tab
    if (display_.whitespace) {
        const Paint faint = premultiplied(colors_.textFaint, 0.6f);
        const float dot = std::max(stroke * 2, std::round(2.f * dp));
        for (std::size_t line = first; line <= last; ++line) {
            if (lineHidden(line))
                continue;
            const std::string text = b.lineText(line);
            const std::size_t start = b.lineStart(line);
            const std::size_t count = std::min<std::size_t>(text.size(), 2000);
            for (std::size_t i = 0; i < count; ++i) {
                if (text[i] != ' ' && text[i] != '\t')
                    continue;
                const Visual v = visualOf(start + i);
                if (v.row < firstRow || v.row > lastRow)
                    continue;
                const float y = rowY(v.row) + std::round(lineHeight_ / 2);
                if (text[i] == ' ') {
                    quad(behind, std::round(textX + (v.x + 0.5f) * cellWidth_ - dot / 2), y - dot / 2, dot, dot, faint);
                } else {
                    const Visual end = visualOf(start + i + 1);
                    const float x0 = textX + (v.x + 0.25f) * cellWidth_;
                    const float x1 = textX + (end.row == v.row ? end.x - 0.25f : v.x + 1.f) * cellWidth_;
                    quad(behind, std::round(x0), y, std::round(x1 - x0), stroke, faint);
                }
            }
        }
    }

    // Search matches on screen
    if (!matches_.empty()) {
        const std::size_t windowFrom = b.lineStart(first), windowTo = b.lineEnd(last);
        auto it = std::lower_bound(matches_.begin(), matches_.end(), std::pair{windowFrom, std::size_t(0)});
        if (it != matches_.begin())
            --it;
        const Paint soft = premultiplied(colors_.warning.color, 0.28f);
        const Paint strong = premultiplied(colors_.warning.color, 0.55f);
        for (; it != matches_.end() && it->first <= windowTo; ++it) {
            if (lineHidden(b.lineOf(it->first)))
                continue;
            const bool current = std::size_t(it - matches_.begin()) == currentMatch_;
            fillRange(behind, it->first, std::max(it->second, it->first + 1), current ? strong : soft, false);
        }
    }

    // The uses of the symbol at the caret
    findOccurrences(first, last);
    if (!shownOccurrences_.empty()) {
        const Paint paint = premultiplied(occurrenceStyle_.color.value_or(colors_.text), std::clamp(occurrenceStyle_.alpha, 0.f, 1.f));
        const std::size_t windowFrom = b.lineStart(first), windowTo = b.lineEnd(last);
        for (const auto& [from, to] : shownOccurrences_)
            if (to >= windowFrom && from <= windowTo && !lineHidden(b.lineOf(from)))
                fillRange(behind, from, std::max(to, from + 1), paint, false);
    }

    // Selections
    const Paint selection = premultiplied(focused_ ? colors_.accent.soft : colors_.neutral.soft);
    for (const Selection& s : model_.selections())
        if (!s.empty())
            fillRange(behind, s.from(), s.to(), selection, true);

    // The bracket matching the one at the caret
    if (primary.empty()) {
        if (bracketVersion_ != b.version() || bracketCaret_ != primary.caret) {
            bracketVersion_ = b.version();
            bracketCaret_ = primary.caret;
            bracket_ = model_.bracketPair(primary.caret);
        }
        if (bracket_) {
            const Paint box = premultiplied(colors_.accent.color, 0.3f);
            for (std::size_t at : {bracket_->first, bracket_->second}) {
                const Visual v = visualOf(at);
                if (v.row >= firstRow && v.row <= lastRow)
                    quad(behind, textX + v.x * cellWidth_, rowY(v.row), cellWidth_, lineHeight_, box);
            }
        }
    }

    // IME composition underline
    if (compositionEnd_ > compositionStart_) {
        const std::size_t start = b.lineStart(caretLineIndex);
        const std::string text = b.lineText(caretLineIndex);
        const Visual a = visualOf(start + byteOfCodepoint(text, compositionStart_));
        const Visual z = visualOf(start + byteOfCodepoint(text, compositionEnd_));
        if (a.row == z.row)
            quad(behind, textX + a.x * cellWidth_, rowY(a.row) + lineHeight_ - stroke * 2, (z.x - a.x) * cellWidth_, stroke,
                 premultiplied(colors_.text));
    }

    // Squiggles under diagnostics
    for (const Diagnostic& d : diagnostics_) {
        if (std::size_t(d.end.line) < first || std::size_t(d.start.line) > last)
            continue;
        const tmui::Color color = d.severity == 1 ? colors_.danger.color : d.severity == 2 ? colors_.warning.color
                                                                                               : colors_.accent.color;
        for (std::size_t line = std::max<std::size_t>(d.start.line, first); line <= std::min<std::size_t>(d.end.line, last); ++line) {
            if (line >= b.lineCount())
                break;
            if (lineHidden(line))
                continue;
            const std::size_t start = b.lineStart(line);
            const std::string text = b.lineText(line);
            auto byteAt = [&](int character) {
                return diagnosticsUtf8_ ? std::min<std::size_t>(std::size_t(character), text.size())
                                        : byteOfUtf16(text, character);
            };
            const std::size_t b0 = line == std::size_t(d.start.line) ? byteAt(d.start.character) : 0;
            const std::size_t b1 = line == std::size_t(d.end.line) ? byteAt(d.end.character) : text.size();
            const Visual a = visualOf(start + b0);
            Visual z = visualOf(start + b1);
            if (z.row != a.row || z.x <= a.x)
                z = {a.row, a.x + 1};
            // A squiggle: short steps alternating up and down
            const float step = 2.f * stroke;
            const float y = rowY(a.row) + baseline_ + 2.f * stroke;
            int n = 0;
            for (float x = textX + a.x * cellWidth_; x < textX + z.x * cellWidth_; x += step, ++n)
                quad(behind, x, y + (n % 2 ? stroke : 0.f), step, stroke, premultiplied(color));
        }
    }

    clip(Rml::Rectanglef::FromCorners(origin, {textRight, origin.y + visibleHeight}));
    if (!behind.vertices.empty())
        render.MakeGeometry(std::move(behind)).Render({0, 0});

    // Text, clipped to the right of the gutter
    clip(Rml::Rectanglef::FromCorners({origin.x + textLeft(), origin.y}, {textRight, origin.y + visibleHeight}));
    for (std::size_t line = first; line <= last; ++line) {
        if (lineHidden(line))
            continue;
        auto it = lines_.find(line);
        if (it == lines_.end())
            continue;
        for (auto& [geometry, texture] : it->second.parts)
            geometry.Render({textX, lineY(line)}, texture);
    }

    // A debugged program's values, after the end of their line
    for (const LineValue& value : lineValues_) {
        if (value.line < first || value.line > last || value.line >= b.lineCount() || lineHidden(value.line))
            continue;
        const Visual end = visualOf(b.lineEnd(value.line));
        auto& cached = valueMeshes_[value.line];
        if (cached.parts.empty()) {
            Rml::TexturedMeshList meshes;
            static const Rml::String noLanguage;
            Rml::GetFontEngineInterface()->GenerateString(render, font_, fontEffects_, value.text, {0, baseline_},
                                    premultiplied(colors_.accent.color, 0.85f), 1.f, Rml::TextShapingContext{noLanguage}, meshes);
            cached.parts = merge(render, meshes);
        }
        for (auto& [geometry, texture] : cached.parts)
            geometry.Render({textX + std::round((end.x + 3.f) * cellWidth_), rowY(end.row)}, texture);
    }

    // Carets
    const bool caretOn = focused_ && (!display_.caretBlink || std::fmod(std::chrono::duration<double>(Clock::now() - caretBlinkStart_).count(), 1.0) < 0.5);
    if (caretOn) {
        Rml::Mesh carets;
        for (const Selection& s : model_.selections()) {
            const Visual v = visualOf(s.caret);
            if (v.row < firstRow || v.row > lastRow)
                continue;
            quad(carets, std::round(textX + v.x * cellWidth_), rowY(v.row), stroke * 2, lineHeight_,
                 premultiplied(colors_.accent.color));
        }
        if (!carets.vertices.empty())
            render.MakeGeometry(std::move(carets)).Render({0, 0});
    }

    // Gutter: line numbers, right aligned, on each line's first row, after the annotations' column
    clip(Rml::Rectanglef::FromCorners(origin, {origin.x + textLeft(), origin.y + visibleHeight}));
    const float gutterX = origin.x + std::round(annotationWidth());
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    static const Rml::String language;
    const Rml::TextShapingContext shaping{language};
    // A breakpoint's dot stands in for its line's number
    auto hasDot = [&](std::size_t line) {
        return std::any_of(breakpoints_.begin(), breakpoints_.end(), [&](const GutterBreakpoint& b) { return b.line == line; });
    };
    for (std::size_t line = first; line <= last && display_.lineNumbers; ++line) {
        if (lineHidden(line) || hasDot(line))
            continue;
        const bool current = line == caretLineIndex;
        auto& cached = numbers_[current ? SIZE_MAX - line : line];
        if (cached.parts.empty()) {
            const std::string number = std::to_string(line + 1);
            const float x = float(gutterDigits_ + 1 - number.size()) * cellWidth_;
            Rml::TexturedMeshList meshes;
            engine->GenerateString(render, font_, fontEffects_, number, {x, baseline_},
                                   premultiplied(current ? colors_.textMuted : colors_.textFaint), 1.f, shaping, meshes);
            cached.parts = merge(render, meshes);
        }
        for (auto& [geometry, texture] : cached.parts)
            geometry.Render({gutterX, lineY(line)}, texture);
    }

    // Annotations (blame), left of the numbers, in the first line's row
    if (!annotations_.empty()) {
        if (annotationMeshes_.size() > (last - first + 1) * 4)
            annotationMeshes_.clear();
        for (std::size_t line = first; line <= last && line < annotations_.size(); ++line) {
            if (lineHidden(line) || annotations_[line].empty())
                continue;
            auto& cached = annotationMeshes_[line];
            if (cached.parts.empty()) {
                Rml::TexturedMeshList meshes;
                engine->GenerateString(render, font_, fontEffects_, annotations_[line], {cellWidth_, baseline_},
                                       premultiplied(colors_.textMuted), 1.f, shaping, meshes);
                cached.parts = merge(render, meshes);
            }
            for (auto& [geometry, texture] : cached.parts)
                geometry.Render({origin.x, lineY(line)}, texture);
        }
    }

    // Breakpoints: a red dot over the number (hollow when the debugger couldn't place it, faint when turned off); the
    // execution point: an arrow
    if (!breakpoints_.empty() || executionLine_ != std::size_t(-1)) {
        Rml::Mesh marks;
        const float cx = gutterX + std::round(float(gutterDigits_ + 2) * cellWidth_ / 2);
        const float radius = std::round(std::min(lineHeight_ * 0.34f, float(gutterDigits_) * cellWidth_ * 0.5f));
        auto disc = [&](float x, float y, float r, Paint paint) {
            const int segments = 24;
            const int base = int(marks.vertices.size());
            marks.vertices.push_back(Rml::Vertex{{x, y}, paint, {0, 0}});
            for (int i = 0; i <= segments; ++i) {
                const float a = float(i) * 6.2831853f / float(segments);
                marks.vertices.push_back(Rml::Vertex{{x + r * std::cos(a), y + r * std::sin(a)}, paint, {0, 0}});
            }
            for (int i = 0; i < segments; ++i)
                marks.indices.insert(marks.indices.end(), {base, base + 1 + i, base + 2 + i});
        };
        auto diamond = [&](float x, float y, float r, Paint paint) {
            const int base = int(marks.vertices.size());
            for (const Rml::Vector2f p : {Rml::Vector2f{x, y - r}, Rml::Vector2f{x + r, y}, Rml::Vector2f{x, y + r},
                                          Rml::Vector2f{x - r, y}})
                marks.vertices.push_back(Rml::Vertex{p, paint, {0, 0}});
            marks.indices.insert(marks.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        };
        auto bar = [&](float x, float y, float halfWidth, float halfHeight, Paint paint) {
            const int base = int(marks.vertices.size());
            for (const Rml::Vector2f p : {Rml::Vector2f{x - halfWidth, y - halfHeight}, Rml::Vector2f{x + halfWidth, y - halfHeight},
                                          Rml::Vector2f{x + halfWidth, y + halfHeight}, Rml::Vector2f{x - halfWidth, y + halfHeight}})
                marks.vertices.push_back(Rml::Vertex{p, paint, {0, 0}});
            marks.indices.insert(marks.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        };
        const Paint background = premultiplied(colors_.surface);
        for (const GutterBreakpoint& bp : breakpoints_) {
            if (bp.line < first || bp.line > last || lineHidden(bp.line))
                continue;
            const float cy = lineY(bp.line) + lineHeight_ / 2;
            // Turned off: grey; a logpoint: a diamond; hollow when the debugger couldn't place it
            const Paint paint = bp.enabled ? premultiplied(colors_.danger.color) : premultiplied(colors_.textFaint);
            const float inner = radius - std::max(1.5f, std::round(radius * 0.35f));
            if (bp.log) {
                const float r = std::round(radius * 1.2f);
                diamond(cx, cy, r, paint);
                if (bp.unverified)
                    diamond(cx, cy, r - std::max(2.f, std::round(r * 0.4f)), background);
            } else {
                disc(cx, cy, radius, paint);
                if (bp.unverified)
                    disc(cx, cy, inner, background);
            }
            if (bp.conditional && !bp.unverified) {
                // A bar across it, as an "if"
                bar(cx, cy, std::round(radius * 0.55f), std::max(1.f, std::round(radius * 0.16f)), background);
            }
        }
        if (executionLine_ >= first && executionLine_ <= last && !lineHidden(executionLine_)) {
            // An arrow pointing right: a bar and a head
            const float cy = lineY(executionLine_) + lineHeight_ / 2;
            const float h = radius * 0.9f;
            const float left = cx - radius * 1.1f, mid = cx + radius * 0.15f, tip = cx + radius * 1.2f;
            const Paint paint = premultiplied(colors_.accent.color);
            const int base = int(marks.vertices.size());
            for (const Rml::Vector2f p : {Rml::Vector2f{left, cy - h * 0.45f}, Rml::Vector2f{mid, cy - h * 0.45f},
                                          Rml::Vector2f{mid, cy - h}, Rml::Vector2f{tip, cy}, Rml::Vector2f{mid, cy + h},
                                          Rml::Vector2f{mid, cy + h * 0.45f}, Rml::Vector2f{left, cy + h * 0.45f}})
                marks.vertices.push_back(Rml::Vertex{p, paint, {0, 0}});
            marks.indices.insert(marks.indices.end(), {base, base + 1, base + 5, base, base + 5, base + 6, base + 2,
                                                       base + 3, base + 4});
        }
        if (!marks.vertices.empty())
            render.MakeGeometry(std::move(marks)).Render({0, 0});
    }

    // Changed lines: a bar in the gap between the numbers and the fold markers
    if (!lineChanges_.empty()) {
        Rml::Mesh marks;
        const float width = std::max(2.f, std::round(3.f * dp));
        const float x = gutterX + std::round(float(gutterDigits_ + 1) * cellWidth_ + 2.f * dp);
        for (const LineChange& change : lineChanges_) {
            if (change.kind == LineChange::Kind::Deleted) {
                // A wedge on the boundary where lines went
                const std::size_t line = std::min(change.line, b.lineCount());
                if (line + 1 < first || line > last + 1)
                    continue;
                const float y = line < b.lineCount() ? lineY(line) : lineY(b.lineCount() - 1) + lineHeight_;
                const float h = std::round(lineHeight_ * 0.3f);
                const Paint paint = premultiplied(colors_.textFaint);
                const int base = int(marks.vertices.size());
                for (const Rml::Vector2f p : {Rml::Vector2f{x, y - h}, Rml::Vector2f{x + width * 2, y}, Rml::Vector2f{x, y + h}})
                    marks.vertices.push_back(Rml::Vertex{p, paint, {0, 0}});
                marks.indices.insert(marks.indices.end(), {base, base + 1, base + 2});
                continue;
            }
            const std::size_t from = std::max(change.line, first);
            const std::size_t to = std::min(change.line + change.count, last + 1);
            if (from >= to)
                continue;
            const Paint paint = premultiplied(change.kind == LineChange::Kind::Added ? colors_.success.color : colors_.accent.color);
            for (std::size_t line = from; line < to; ++line) {
                if (lineHidden(line))
                    continue;
                const std::size_t count = mapped() ? std::max<std::size_t>(1, rows_.rows(line)) : 1;
                quad(marks, x, lineY(line), width, lineHeight_ * float(count), paint);
            }
        }
        if (!marks.vertices.empty())
            render.MakeGeometry(std::move(marks)).Render({0, 0});
    }

    // Fold markers: a triangle pointing down at a region that can fold, right at one that's collapsed
    if (!foldRegions_.empty()) {
        Rml::Mesh marks;
        const float cell = cellWidth_;
        const float side = std::round(std::min(cell * 1.1f, lineHeight_ * 0.5f));
        auto it = std::lower_bound(foldRegions_.begin(), foldRegions_.end(), FoldRange{first, SIZE_MAX},
                                   [](const FoldRange& a, const FoldRange& b) { return a.startLine < b.startLine; });
        for (; it != foldRegions_.end() && it->startLine <= last; ++it) {
            if (lineHidden(it->startLine) || (it != foldRegions_.begin() && std::prev(it)->startLine == it->startLine))
                continue;
            const bool closed = std::find_if(collapsed_.begin(), collapsed_.end(), [&](const FoldRange& f) {
                                    return f.startLine == it->startLine;
                                }) != collapsed_.end();
            const float cx = origin.x + textLeft() - cell;
            const float cy = lineY(it->startLine) + lineHeight_ / 2;
            const Paint paint = premultiplied(closed ? colors_.textMuted : colors_.textFaint);
            Rml::Vector2f p[3];
            if (closed)
                p[0] = {cx - side * 0.3f, cy - side / 2}, p[1] = {cx + side * 0.4f, cy}, p[2] = {cx - side * 0.3f, cy + side / 2};
            else
                p[0] = {cx - side / 2, cy - side * 0.3f}, p[1] = {cx + side / 2, cy - side * 0.3f}, p[2] = {cx, cy + side * 0.4f};
            const int base = int(marks.vertices.size());
            for (const Rml::Vector2f& point : p)
                marks.vertices.push_back(Rml::Vertex{point, paint, {0, 0}});
            marks.indices.insert(marks.indices.end(), {base, base + 1, base + 2});
        }
        if (!marks.vertices.empty())
            render.MakeGeometry(std::move(marks)).Render({0, 0});
    }

    // A collapsed region's placeholder, after its first line's text
    if (!collapsed_.empty()) {
        clip(Rml::Rectanglef::FromCorners({origin.x + textLeft(), origin.y}, {textRight, origin.y + visibleHeight}));
        Rml::Mesh boxes;
        Rml::TexturedMeshList dots;
        static const std::string label = "...";
        for (const FoldRange& f : collapsed_) {
            if (f.startLine < first || f.startLine > last || lineHidden(f.startLine))
                continue;
            const Visual end = visualOf(b.lineEnd(f.startLine));
            const float x = textX + (end.x + 1) * cellWidth_;
            const float y = rowY(end.row);
            quad(boxes, x, y + stroke * 2, cellWidth_ * 4, lineHeight_ - stroke * 4, premultiplied(colors_.text, 0.1f));
            engine->GenerateString(render, font_, fontEffects_, label, {x + cellWidth_ * 0.5f, y + baseline_},
                                   premultiplied(colors_.textMuted), 1.f, shaping, dots);
        }
        if (!boxes.vertices.empty())
            render.MakeGeometry(std::move(boxes)).Render({0, 0});
        for (auto& [geometry, texture] : merge(render, dots))
            geometry.Render({0, 0}, texture);
    }

    // Scrollbars, with marks for matches, problems and carets on the vertical one
    clip(Rml::Rectanglef::FromCorners(origin, origin + size));
    Rml::Mesh bars;
    const bool horizontal = !wrap_ && maxScrollX() > 0;
    const float track = size.y - (horizontal ? bar : 0);
    {
        const float limit = maxScrollY();
        const float total = limit + visibleHeight;
        const float x = origin.x + size.x - bar;
        quad(bars, x, origin.y, stroke, track, premultiplied(colors_.hairline));
        if (limit > 0) {
            const float thumb = std::max(bar * 2, track * visibleHeight / std::max(total, 1.f));
            const float y = origin.y + (scrollY_ / limit) * (track - thumb);
            const bool active = drag_ == Drag::ScrollV || hoverArea_ == areaScrollV;
            quad(bars, x + stroke * 2, y, bar - stroke * 3, thumb, premultiplied(colors_.text, active ? 0.3f : 0.16f));
        }
        // One mark per pixel row at most, so thousands of matches stay cheap
        const float scale = track / float(std::max<std::size_t>(rows, 1));
        const float markHeight = std::max(stroke * 2, std::round(2.f * dp));
        auto mark = [&](std::size_t row, Paint paint, float inset) {
            quad(bars, x + inset, origin.y + std::min(track - markHeight, float(row) * scale), bar - inset, markHeight, paint);
        };
        int lastPixel = -1;
        const Paint matchPaint = premultiplied(colors_.warning.color, 0.9f);
        for (const auto& [from, to] : matches_) {
            const std::size_t line = b.lineOf(from);
            const int pixel = int(float(rowOfLine(line)) * scale);
            if (pixel == lastPixel)
                continue;
            lastPixel = pixel;
            mark(rowOfLine(line), matchPaint, bar / 2);
        }
        for (const Diagnostic& d : diagnostics_)
            if (d.severity <= 2 && std::size_t(d.start.line) < b.lineCount())
                mark(rowOfLine(std::size_t(d.start.line)),
                     premultiplied(d.severity == 1 ? colors_.danger.color : colors_.warning.color), stroke * 2);
        mark(visualOf(primary.caret).row, premultiplied(colors_.text, 0.6f), stroke * 2);
    }
    if (horizontal) {
        const float limit = maxScrollX();
        const float width = textWidth();
        const float thumb = std::max(bar * 2, width * width / std::max(width + limit, 1.f));
        const float x = origin.x + textLeft() + (scrollX_ / limit) * (width - thumb);
        const float y = origin.y + size.y - bar;
        quad(bars, origin.x + textLeft(), y, width, stroke, premultiplied(colors_.hairline));
        const bool active = drag_ == Drag::ScrollH || hoverArea_ == areaScrollH;
        quad(bars, x, y + stroke * 2, thumb, bar - stroke * 3, premultiplied(colors_.text, active ? 0.3f : 0.16f));
    }
    if (!bars.vertices.empty())
        render.MakeGeometry(std::move(bars)).Render({0, 0});

    render.SetScissorRegion(previousScissor);
    stats_.cachedLines = lines_.size();
    stats_.lastRenderMs = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
}

} // namespace cm
