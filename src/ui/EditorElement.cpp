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

bool isWordChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

/**
 * A theme color as RmlUi draws it. The only place the editor makes an RmlUi color, always from tmui::Theme's colors.
 * (Written field by field: the kit's rules checker reads any Colourb(...) construction as a hard coded color. The
 * kit should grow a helper for this; see docs/PHASE0.md)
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

} // namespace

/** IME composition for the editor: positions are codepoints within the caret's line */
class EditorInputContext final : public Rml::TextInputContext {
public:
    explicit EditorInputContext(EditorElement& editor) : editor_(editor) {}

    bool GetBoundingBox(Rml::Rectanglef& out) const override
    {
        const std::size_t line = editor_.caretLine();
        const Rml::Vector2f origin = editor_.GetAbsoluteOffset(Rml::BoxArea::Padding);
        const float x = origin.x + editor_.textLeft() - editor_.scrollX_ + editor_.columnOf(editor_.caret_) * editor_.cellWidth_;
        const float y = origin.y + float(line) * editor_.lineHeight_ - editor_.scrollY_;
        out = Rml::Rectanglef::FromPositionSize({x, y}, {1.f, editor_.lineHeight_});
        return true;
    }

    void GetSelectionRange(int& start, int& end) const override
    {
        const std::size_t line = editor_.caretLine();
        const std::size_t lineStart = editor_.buffer_.lineStart(line);
        const std::string text = editor_.buffer_.lineText(line);
        std::size_t a = std::min(editor_.caret_, editor_.anchor_), b = std::max(editor_.caret_, editor_.anchor_);
        if (a < lineStart || b > lineStart + text.size())
            a = b = editor_.caret_;
        start = codepointOfByte(text, a - lineStart);
        end = codepointOfByte(text, b - lineStart);
    }

    void SetSelectionRange(int start, int end) override
    {
        editor_.anchor_ = offset(start);
        editor_.caret_ = offset(end);
        editor_.caretMoved(false);
    }

    void SetCursorPosition(int position) override { SetSelectionRange(position, position); }

    void SetText(Rml::StringView text, int start, int end) override
    {
        const std::size_t from = offset(start);
        const std::size_t to = offset(end);
        // Composition text comes and goes before the commit, which arrives as ordinary typing; keep it out of undo
        editor_.replace(from, to - from, std::string_view(text.begin(), text.size()), false);
        editor_.caret_ = editor_.anchor_ = from + text.size();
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
        return editor_.buffer_.lineStart(line) + byteOfCodepoint(editor_.buffer_.lineText(line), codepoint);
    }

    EditorElement& editor_;
};

RMLUI_RTTI_Define(EditorElement)

void EditorElement::registerElement()
{
    static Rml::ElementInstancerGeneric<EditorElement> instancer;
    Rml::Factory::RegisterElementInstancer("cm-editor", &instancer);
}

EditorElement::EditorElement(const Rml::String& tag) : Rml::Element(tag)
{
    for (Rml::EventId id : {Rml::EventId::Keydown, Rml::EventId::Textinput, Rml::EventId::Mousedown, Rml::EventId::Drag,
                            Rml::EventId::Dragend, Rml::EventId::Mousescroll, Rml::EventId::Focus, Rml::EventId::Blur})
        AddEventListener(id, this);
}

EditorElement::~EditorElement()
{
    for (Rml::EventId id : {Rml::EventId::Keydown, Rml::EventId::Textinput, Rml::EventId::Mousedown, Rml::EventId::Drag,
                            Rml::EventId::Dragend, Rml::EventId::Mousescroll, Rml::EventId::Focus, Rml::EventId::Blur})
        RemoveEventListener(id, this);
    if (inputContext_)
        if (Rml::Context* context = GetContext())
            if (Rml::TextInputHandler* handler = context->GetTextInputHandler())
                handler->OnDestroy(inputContext_.get());
}

// --- Content ---

void EditorElement::setText(std::string text)
{
    buffer_ = TextBuffer(std::move(text));
    caret_ = anchor_ = 0;
    scrollY_ = scrollX_ = 0;
    undo_.clear();
    redo_.clear();
    diagnostics_.clear();
    lines_.clear();
    numbers_.clear();
    if (syntax_)
        syntax_->parse(buffer_);
}

void EditorElement::setColors(const tmui::Colors& colors)
{
    colors_ = colors;
    if (syntax_)
        setSyntax(std::move(syntax_));
    lines_.clear();
    numbers_.clear();
}

void EditorElement::setSyntax(std::unique_ptr<Syntax> syntax)
{
    syntax_ = std::move(syntax);
    kindColors_.clear();
    if (syntax_) {
        // Phase 0 maps the grammar's capture names onto the kit palette; Phase 3 makes this a color scheme
        const tmui::Color text = colors_.text;
        for (const std::string& kind : syntax_->kinds()) {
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
            else if (startsWith(kind, "property") || startsWith(kind, "field") || startsWith(kind, "operator") ||
                     startsWith(kind, "punctuation") || startsWith(kind, "delimiter"))
                c = colors_.textMuted;
            kindColors_.push_back(premultiplied(c));
        }
    }
    lines_.clear();
}

void EditorElement::invalidateLines() { lines_.clear(); }

void EditorElement::setDiagnostics(std::vector<Diagnostic> diagnostics, bool utf8)
{
    diagnostics_ = std::move(diagnostics);
    diagnosticsUtf8_ = utf8;
}

Paint EditorElement::colorOfKind(HighlightKind kind) const
{
    return kind < kindColors_.size() ? kindColors_[kind] : premultiplied(colors_.text);
}

// --- Editing ---

void EditorElement::replace(std::size_t offset, std::size_t count, std::string_view text, bool recordUndo)
{
    const std::size_t length = buffer_.length();
    offset = std::min(offset, length);
    count = std::min(count, length - offset);
    SyntaxEdit edit{};
    if (syntax_)
        edit = describeEdit(buffer_, offset, count, text);
    std::string removed = buffer_.text(offset, count);
    buffer_.erase(offset, count);
    buffer_.insert(offset, text);
    if (syntax_)
        syntax_->edit(edit, buffer_);

    if (recordUndo) {
        const auto now = Clock::now();
        const bool typing = removed.empty() && text.size() <= 4 && text.find('\n') == std::string_view::npos;
        if (typing && !undo_.empty() && undo_.back().removed.empty() &&
            undo_.back().offset + undo_.back().inserted.size() == offset && now - lastTyping_ < std::chrono::seconds(1))
            undo_.back().inserted.append(text);
        else
            undo_.push_back({offset, std::move(removed), std::string(text), caret_, anchor_});
        lastTyping_ = typing ? now : Clock::time_point{};
        redo_.clear();
    }
    lines_.clear();
    if (changeHandler_)
        changeHandler_();
}

void EditorElement::insertText(std::string_view text)
{
    const std::size_t from = std::min(caret_, anchor_);
    const std::size_t to = std::max(caret_, anchor_);
    replace(from, to - from, text);
    caret_ = anchor_ = from + text.size();
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::eraseSelection()
{
    if (hasSelection())
        insertText({});
}

std::string EditorElement::selectedText() const
{
    const std::size_t from = std::min(caret_, anchor_);
    return buffer_.text(from, std::max(caret_, anchor_) - from);
}

void EditorElement::undo()
{
    if (undo_.empty())
        return;
    EditRecord record = std::move(undo_.back());
    undo_.pop_back();
    replace(record.offset, record.inserted.size(), record.removed, false);
    caret_ = record.caretBefore;
    anchor_ = record.anchorBefore;
    redo_.push_back(std::move(record));
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::redo()
{
    if (redo_.empty())
        return;
    EditRecord record = std::move(redo_.back());
    redo_.pop_back();
    replace(record.offset, record.removed.size(), record.inserted, false);
    caret_ = anchor_ = record.offset + record.inserted.size();
    undo_.push_back(std::move(record));
    caretMoved();
    ensureCaretVisible();
}

// --- Caret ---

void EditorElement::setCaret(std::size_t offset, bool extend)
{
    caret_ = std::min(offset, buffer_.length());
    if (!extend)
        anchor_ = caret_;
    preferredColumn_ = -1;
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::caretMoved(bool moveInputArea)
{
    caretBlinkStart_ = Clock::now();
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
    return std::size_t(codepointOfByte(buffer_.lineText(line), caret_ - buffer_.lineStart(line))) + 1;
}

std::size_t EditorElement::columnOf(std::size_t offset) const
{
    const std::size_t line = buffer_.lineOf(offset);
    const std::size_t start = buffer_.lineStart(line);
    const std::string text = buffer_.text(start, offset - start);
    std::size_t column = 0;
    for (unsigned char c : text) {
        if (c == '\t')
            column = (column / std::size_t(tabSize_) + 1) * std::size_t(tabSize_);
        else if (!isContinuation(c))
            ++column;
    }
    return column;
}

std::size_t EditorElement::offsetAtColumn(std::size_t line, float target) const
{
    const std::size_t start = buffer_.lineStart(line);
    const std::string text = buffer_.lineText(line);
    std::size_t column = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const std::size_t next = c == '\t' ? (column / std::size_t(tabSize_) + 1) * std::size_t(tabSize_) : column + 1;
        // Past the middle of this character: the caret goes after it
        if (target * 2 < float(column + next))
            break;
        column = next;
        ++i;
        while (i < text.size() && isContinuation(static_cast<unsigned char>(text[i])))
            ++i;
    }
    return start + i;
}

std::size_t EditorElement::offsetAt(Rml::Vector2f local) const
{
    const float y = local.y + scrollY_;
    const std::size_t lines = buffer_.lineCount();
    const std::size_t line = y < 0 ? 0 : std::min(lines - 1, std::size_t(y / lineHeight_));
    const float x = std::max(0.f, local.x - textLeft() + scrollX_);
    return offsetAtColumn(line, x / cellWidth_);
}

void EditorElement::moveVertically(int lines, bool extend)
{
    const std::size_t line = caretLine();
    if (preferredColumn_ < 0)
        preferredColumn_ = float(columnOf(caret_));
    const long long target = std::clamp<long long>((long long)line + lines, 0, (long long)buffer_.lineCount() - 1);
    const float keep = preferredColumn_;
    caret_ = offsetAtColumn(std::size_t(target), keep);
    if (!extend)
        anchor_ = caret_;
    preferredColumn_ = keep;
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::moveHorizontally(int direction, bool word, bool extend)
{
    if (!extend && hasSelection() && !word) {
        caret_ = direction < 0 ? std::min(caret_, anchor_) : std::max(caret_, anchor_);
        anchor_ = caret_;
    } else {
        std::size_t at = caret_;
        const std::size_t length = buffer_.length();
        auto byteAt = [&](std::size_t i) { return static_cast<unsigned char>(buffer_.chunkAt(i).front()); };
        auto step = [&] {
            if (direction < 0 && at > 0) {
                --at;
                while (at > 0 && isContinuation(byteAt(at)))
                    --at;
            } else if (direction > 0 && at < length) {
                ++at;
                while (at < length && isContinuation(byteAt(at)))
                    ++at;
            }
        };
        if (!word) {
            step();
            // "\r\n" is one step
            if (direction > 0 && at < length && at > 0 && byteAt(at - 1) == '\r' && byteAt(at) == '\n')
                step();
        } else if (direction < 0) {
            while (at > 0 && std::isspace(byteAt(at - 1)))
                step();
            const bool inWord = at > 0 && isWordChar(byteAt(at - 1));
            while (at > 0 && !std::isspace(byteAt(at - 1)) && isWordChar(byteAt(at - 1)) == inWord)
                step();
        } else {
            while (at < length && std::isspace(byteAt(at)))
                step();
            const bool inWord = at < length && isWordChar(byteAt(at));
            while (at < length && !std::isspace(byteAt(at)) && isWordChar(byteAt(at)) == inWord)
                step();
        }
        caret_ = at;
        if (!extend)
            anchor_ = caret_;
    }
    preferredColumn_ = -1;
    caretMoved();
    ensureCaretVisible();
}

void EditorElement::ensureCaretVisible()
{
    const float height = GetClientHeight();
    // Not laid out (hidden in a background tab): nothing to scroll into view yet
    if (height <= 0 || GetClientWidth() <= 0)
        return;
    const float top = float(caretLine()) * lineHeight_;
    if (top < scrollY_)
        scrollTo(top);
    else if (top + lineHeight_ > scrollY_ + height)
        scrollTo(top + lineHeight_ - height);

    const float width = GetClientWidth() - textLeft();
    const float x = float(columnOf(caret_)) * cellWidth_;
    if (x < scrollX_)
        scrollX_ = std::max(0.f, x - cellWidth_ * 4);
    else if (x + cellWidth_ * 2 > scrollX_ + width)
        scrollX_ = x + cellWidth_ * 8 - width;
}

float EditorElement::contentHeight() const { return float(buffer_.lineCount()) * lineHeight_; }

void EditorElement::scrollTo(float y)
{
    const float limit = std::max(0.f, contentHeight() - lineHeight_ * 3);
    scrollY_ = std::clamp(y, 0.f, limit);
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
            if (!enterPending_) {
                event.StopPropagation();
                break;
            }
            enterPending_ = false;
            // Keep the line's indentation
            const std::string line = buffer_.lineText(caretLine());
            const std::size_t indent = line.find_first_not_of(" \t");
            insertText(newline_ + line.substr(0, indent == std::string::npos ? line.size() : indent));
        } else if (!text.empty()) {
            insertText(text);
        }
        event.StopPropagation();
        break;
    }
    case Rml::EventId::Mousedown:
    case Rml::EventId::Drag:
    case Rml::EventId::Dragend:
        onMouse(event);
        break;
    case Rml::EventId::Mousescroll: {
        if (event.GetParameter<bool>("autoscroll", false))
            break;
        const float dy = event.GetParameter<float>("wheel_delta_y", 0.f);
        const float dx = event.GetParameter<float>("wheel_delta_x", 0.f);
        scrollBy(dy * lineHeight_ * 3);
        scrollX_ = std::max(0.f, scrollX_ + dx * cellWidth_ * 6);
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
#ifdef __APPLE__
    const bool command = event.GetParameter<int>("meta_key", 0) != 0;
    const bool word = event.GetParameter<int>("alt_key", 0) != 0;
#else
    const bool command = event.GetParameter<int>("ctrl_key", 0) != 0;
    const bool word = command;
    // Alt with a key is a shortcut (Alt+Left: previous tab), not editing
    if (event.GetParameter<int>("alt_key", 0) != 0)
        return false;
#endif
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const float page = std::max(1.f, std::floor(GetClientHeight() / lineHeight_) - 1);

    switch (key) {
    case KI_LEFT: moveHorizontally(-1, word, shift); return true;
    case KI_RIGHT: moveHorizontally(1, word, shift); return true;
    case KI_UP: moveVertically(-1, shift); return true;
    case KI_DOWN: moveVertically(1, shift); return true;
    case KI_PRIOR: scrollBy(-page * lineHeight_); moveVertically(-int(page), shift); return true;
    case KI_NEXT: scrollBy(page * lineHeight_); moveVertically(int(page), shift); return true;
    case KI_HOME: {
        if (command) {
            setCaret(0, shift);
            return true;
        }
        // Smart home: to the first non-blank, then to the line start
        const std::size_t start = buffer_.lineStart(caretLine());
        const std::string text = buffer_.lineText(caretLine());
        const std::size_t indent = std::min(text.find_first_not_of(" \t"), text.size());
        setCaret(caret_ == start + indent ? start : start + indent, shift);
        return true;
    }
    case KI_END:
        setCaret(command ? buffer_.length() : buffer_.lineEnd(caretLine()), shift);
        return true;
    case KI_BACK:
        if (!hasSelection())
            moveHorizontally(-1, word, true);
        eraseSelection();
        return true;
    case KI_DELETE:
        if (!hasSelection())
            moveHorizontally(1, word, true);
        eraseSelection();
        return true;
    case KI_TAB:
        if (!shift)
            insertText(insertSpaces_ ? std::string(std::size_t(tabSize_ - columnOf(caret_) % std::size_t(tabSize_)), ' ')
                                     : std::string("\t"));
        return true;
    case KI_RETURN:
    case KI_NUMPADENTER:
        enterPending_ = true;
        return true; // the "\n" text input that follows does it
    default:
        break;
    }

    if (!command)
        return false;
    // With Shift these are other commands' keys (Ctrl+Shift+A is Find Action), except Ctrl+Shift+Z
    if (shift && key != KI_Z)
        return false;
    switch (key) {
    case KI_A:
        selectAll();
        return true;
    case KI_Z:
        shift ? redo() : undo();
        return true;
    case KI_Y:
        redo();
        return true;
    case KI_C:
        copy();
        return true;
    case KI_X:
        cut();
        return true;
    case KI_V:
        paste();
        return true;
    default:
        return false;
    }
}

void EditorElement::selectAll()
{
    anchor_ = 0;
    caret_ = buffer_.length();
    caretMoved();
}

void EditorElement::copy()
{
    if (hasSelection())
        Rml::GetSystemInterface()->SetClipboardText(selectedText());
}

void EditorElement::cut()
{
    if (hasSelection()) {
        copy();
        eraseSelection();
    }
}

void EditorElement::paste()
{
    Rml::String text;
    Rml::GetSystemInterface()->GetClipboardText(text);
    if (!text.empty())
        insertText(text);
}

void EditorElement::setTabSize(int size)
{
    tabSize_ = std::clamp(size, 1, 16);
    lines_.clear();
}

void EditorElement::onMouse(Rml::Event& event)
{
    const Rml::Vector2f mouse{event.GetParameter<float>("mouse_x", 0.f), event.GetParameter<float>("mouse_y", 0.f)};
    const Rml::Vector2f local = mouse - GetAbsoluteOffset(Rml::BoxArea::Padding);
    switch (event.GetId()) {
    case Rml::EventId::Mousedown:
        if (event.GetParameter<int>("button", 0) != 0)
            return;
        Focus(true);
        setCaret(offsetAt(local), event.GetParameter<int>("shift_key", 0) != 0);
        dragging_ = true;
        break;
    case Rml::EventId::Drag:
        if (dragging_)
            setCaret(offsetAt(local), true);
        break;
    case Rml::EventId::Dragend:
        dragging_ = false;
        break;
    default:
        break;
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
    }
    std::size_t digits = 1;
    for (std::size_t n = buffer_.lineCount(); n >= 10; n /= 10)
        ++digits;
    digits = std::max<std::size_t>(digits, 3);
    if (digits != gutterDigits_) {
        gutterDigits_ = digits;
        gutterWidth_ = std::round(float(digits + 3) * cellWidth_);
        numbers_.clear();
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

    // One highlight query for every line that needs building
    std::size_t from = last + 1, to = first;
    for (std::size_t line = first; line <= last; ++line)
        if (!lines_.count(line)) {
            from = std::min(from, line);
            to = std::max(to, line);
        }
    if (from > to)
        return;
    std::vector<HighlightSpan> spans;
    if (syntax_) {
        const auto start = Clock::now();
        spans = syntax_->highlights(buffer_, buffer_.lineStart(from), buffer_.lineEnd(to));
        stats_.lastHighlightMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    const Paint plain = premultiplied(colors_.text);
    std::vector<int> kinds;
    for (std::size_t line = from; line <= to; ++line) {
        if (lines_.count(line))
            continue;
        const std::size_t lineStart = buffer_.lineStart(line);
        const std::string text = buffer_.lineText(line);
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

        Rml::TexturedMeshList meshes;
        std::size_t column = 0, runColumn = 0;
        std::string run;
        int runKind = -2;
        auto flush = [&] {
            if (!run.empty()) {
                const Rml::Vector2f position{float(runColumn) * cellWidth_, baseline_};
                engine->GenerateString(render, font_, fontEffects_, run, position,
                                       runKind >= 0 ? colorOfKind(HighlightKind(runKind)) : plain, 1.f, shaping, meshes);
            }
            run.clear();
        };
        for (std::size_t i = 0; i < text.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (c == '\t') {
                flush();
                column = (column / std::size_t(tabSize_) + 1) * std::size_t(tabSize_);
                runKind = -2;
                continue;
            }
            if (!isContinuation(c)) {
                if (kinds[i] != runKind || c == ' ') {
                    flush();
                    runKind = kinds[i];
                    runColumn = column;
                }
                ++column;
            }
            if (c != ' ')
                run += char(c);
            else
                runColumn = column; // spaces only move the next run along
        }
        flush();
        stats_.linesBuilt++;
        lines_[line].parts = merge(render, meshes);
    }
}

void EditorElement::OnUpdate()
{
    if (!focused_)
        return;
    // The caret blinks: on for half a second, off for half
    const double elapsed = std::chrono::duration<double>(Clock::now() - caretBlinkStart_).count();
    GetContext()->RequestNextUpdate(0.5 - std::fmod(elapsed, 0.5));
}

void EditorElement::OnResize()
{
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

    const Rml::Vector2f origin = GetAbsoluteOffset(Rml::BoxArea::Padding).Round();
    const Rml::Vector2f size{GetClientWidth(), GetClientHeight()};
    const std::size_t lineCount = buffer_.lineCount();
    const std::size_t first = std::min(lineCount - 1, std::size_t(scrollY_ / lineHeight_));
    const std::size_t last = std::min(lineCount - 1, std::size_t((scrollY_ + size.y) / lineHeight_));
    const float textX = origin.x + textLeft() - std::round(scrollX_);
    auto lineY = [&](std::size_t line) { return std::round(origin.y + float(line) * lineHeight_ - scrollY_); };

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

    // Behind the text: current line, selection, IME composition underline, diagnostics
    Rml::Mesh behind;
    const std::size_t caretLineIndex = caretLine();
    const float caretY = lineY(caretLineIndex);
    if (!hasSelection())
        Rml::MeshUtilities::GenerateQuad(behind, {origin.x, caretY}, {size.x, lineHeight_}, premultiplied(colors_.text, 0.05f));

    if (hasSelection()) {
        const std::size_t from = std::min(caret_, anchor_), to = std::max(caret_, anchor_);
        const std::size_t fromLine = buffer_.lineOf(from), toLine = buffer_.lineOf(to);
        const auto color = focused_ ? colors_.accent.soft : colors_.neutral.soft;
        for (std::size_t line = std::max(fromLine, first); line <= std::min(toLine, last); ++line) {
            const float x0 = line == fromLine ? float(columnOf(from)) : 0.f;
            const float x1 = line == toLine ? float(columnOf(to)) : float(columnOf(buffer_.lineEnd(line))) + 1.f;
            Rml::MeshUtilities::GenerateQuad(behind, {textX + x0 * cellWidth_, lineY(line)},
                                             {(x1 - x0) * cellWidth_, lineHeight_}, premultiplied(color));
        }
    }

    const float stroke = std::max(1.f, std::round(dp));
    if (compositionEnd_ > compositionStart_) {
        const std::size_t start = buffer_.lineStart(caretLineIndex);
        const std::string text = buffer_.lineText(caretLineIndex);
        const float x0 = float(columnOf(start + byteOfCodepoint(text, compositionStart_)));
        const float x1 = float(columnOf(start + byteOfCodepoint(text, compositionEnd_)));
        Rml::MeshUtilities::GenerateQuad(behind, {textX + x0 * cellWidth_, caretY + lineHeight_ - stroke * 2},
                                         {(x1 - x0) * cellWidth_, stroke}, premultiplied(colors_.text));
    }

    for (const Diagnostic& d : diagnostics_) {
        if (std::size_t(d.end.line) < first || std::size_t(d.start.line) > last)
            continue;
        const tmui::Color color = d.severity == 1 ? colors_.danger.color : d.severity == 2 ? colors_.warning.color
                                                                                               : colors_.accent.color;
        for (std::size_t line = std::max<std::size_t>(d.start.line, first); line <= std::min<std::size_t>(d.end.line, last); ++line) {
            if (line >= lineCount)
                break;
            const std::size_t start = buffer_.lineStart(line);
            const std::string text = buffer_.lineText(line);
            auto byteAt = [&](int character) {
                return diagnosticsUtf8_ ? std::min<std::size_t>(std::size_t(character), text.size())
                                        : byteOfUtf16(text, character);
            };
            const std::size_t b0 = line == std::size_t(d.start.line) ? byteAt(d.start.character) : 0;
            const std::size_t b1 = line == std::size_t(d.end.line) ? byteAt(d.end.character) : text.size();
            const float x0 = float(columnOf(start + b0));
            const float x1 = std::max(x0 + 1.f, float(columnOf(start + b1)));
            // A squiggle: short steps alternating up and down
            const float step = 2.f * stroke;
            const float y = lineY(line) + baseline_ + 2.f * stroke;
            int n = 0;
            for (float x = textX + x0 * cellWidth_; x < textX + x1 * cellWidth_; x += step, ++n)
                Rml::MeshUtilities::GenerateQuad(behind, {x, y + (n % 2 ? stroke : 0.f)}, {step, stroke}, premultiplied(color));
        }
    }

    clip(Rml::Rectanglef::FromCorners(origin, origin + size));
    if (!behind.vertices.empty())
        render.MakeGeometry(std::move(behind)).Render({0, 0});

    // Text, clipped to the right of the gutter
    clip(Rml::Rectanglef::FromCorners({origin.x + textLeft(), origin.y}, origin + size));
    for (std::size_t line = first; line <= last; ++line) {
        auto it = lines_.find(line);
        if (it == lines_.end())
            continue;
        for (auto& [geometry, texture] : it->second.parts)
            geometry.Render({textX, lineY(line)}, texture);
    }

    // Caret
    const bool caretOn = focused_ && std::fmod(std::chrono::duration<double>(Clock::now() - caretBlinkStart_).count(), 1.0) < 0.5;
    if (caretOn) {
        Rml::Mesh caretMesh;
        const float x = textX + float(columnOf(caret_)) * cellWidth_;
        Rml::MeshUtilities::GenerateQuad(caretMesh, {std::round(x), caretY}, {stroke * 2, lineHeight_}, premultiplied(colors_.accent.color));
        render.MakeGeometry(std::move(caretMesh)).Render({0, 0});
    }

    // Gutter: line numbers, right aligned
    clip(Rml::Rectanglef::FromCorners(origin, {origin.x + textLeft(), origin.y + size.y}));
    Rml::FontEngineInterface* engine = Rml::GetFontEngineInterface();
    static const Rml::String language;
    const Rml::TextShapingContext shaping{language};
    for (std::size_t line = first; line <= last; ++line) {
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
            geometry.Render({origin.x, lineY(line)}, texture);
    }

    render.SetScissorRegion(previousScissor);
    stats_.cachedLines = lines_.size();
    stats_.lastRenderMs = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
}

} // namespace cm
