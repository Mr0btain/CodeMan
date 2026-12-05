#include "CodeCompletion.hpp"

#include "EditorArea.hpp"
#include "LanguageServers.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"
#include "ui/Markdown.hpp"

#include <tmui/App.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cctype>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

/** Rows rendered at most: past this, typing more narrows it down */
constexpr std::size_t maxRows = 200;

std::string px(float value) { return std::to_string(int(value)) + "px"; }

bool wordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80); }

/** Where the name that ends at [offset] starts */
std::size_t wordStart(const TextBuffer& buffer, std::size_t offset)
{
    const std::size_t lineStart = buffer.lineStart(buffer.lineOf(offset));
    std::size_t from = offset;
    while (from > lineStart && wordChar(buffer.at(from - 1)))
        --from;
    return from;
}

std::size_t wordEnd(const TextBuffer& buffer, std::size_t offset)
{
    const std::size_t end = buffer.lineEnd(buffer.lineOf(offset));
    while (offset < end && wordChar(buffer.at(offset)))
        ++offset;
    return offset;
}

struct KindStyle {
    const char* letter;
    const char* tone;
};

/** CompletionItemKind as a letter and a tone, like the Structure window's */
KindStyle styleOf(int kind)
{
    switch (kind) {
    case 2: return {"m", "cm-kind-warning"};  // method
    case 3: return {"f", "cm-kind-warning"};  // function
    case 4: return {"f", "cm-kind-warning"};  // constructor
    case 5: return {"v", "cm-kind-success"};  // field
    case 6: return {"v", "cm-kind-success"};  // variable
    case 7: return {"C", "cm-kind-accent"};   // class
    case 8: return {"I", "cm-kind-accent"};   // interface
    case 9: return {"N", "cm-kind-neutral"};  // module
    case 10: return {"p", "cm-kind-success"}; // property
    case 13: return {"E", "cm-kind-success"}; // enum
    case 14: return {"k", "cm-kind-neutral"}; // keyword
    case 15: return {"s", "cm-kind-neutral"}; // snippet
    case 17: return {"F", "cm-kind-neutral"}; // file
    case 19: return {"D", "cm-kind-neutral"}; // folder
    case 20: return {"e", "cm-kind-success"}; // enum member
    case 21: return {"c", "cm-kind-success"}; // constant
    case 22: return {"S", "cm-kind-accent"};  // struct
    case 25: return {"T", "cm-kind-accent"};  // type parameter
    case 1: return {"#", "cm-kind-danger"};   // text: clangd uses it for macros
    default: return {"•", "cm-kind-neutral"};
    }
}

/** The server's trigger characters for a capability: completionProvider.triggerCharacters */
bool isTrigger(const LspClient& client, const char* provider, const char* list, const std::string& c)
{
    const Json& caps = client.capabilities();
    const auto it = caps.find(provider);
    if (it == caps.end() || !it->is_object() || !it->contains(list) || !(*it)[list].is_array())
        return false;
    for (const Json& t : (*it)[list])
        if (t.is_string() && t.get<std::string>() == c)
            return true;
    return false;
}

/** Moves [range] for a change at [offset] that removed [removed] bytes and inserted [inserted] */
void shiftRange(std::pair<std::size_t, std::size_t>& range, std::size_t offset, std::size_t removed, std::size_t inserted)
{
    auto& [from, to] = range;
    if (offset + removed <= from && !(removed == 0 && offset == from && to > from)) {
        // Before the range (an insertion right at a non-empty range's start belongs to it)
        from = from + inserted - removed;
        to = to + inserted - removed;
    } else if (offset <= to) {
        // In it: it grows or shrinks
        const std::size_t end = std::max(to, offset + removed);
        to = end + inserted - removed;
        from = std::min(from, offset);
    }
}

} // namespace

CodeCompletion::CodeCompletion(tmui::App& app, Rml::ElementDocument* document, EditorArea& editors, LanguageServers& servers)
    : app_(app), document_(document), editors_(editors), servers_(servers)
{
    Rml::ElementPtr popup = document_->CreateElement("div");
    popup->SetClassNames("cm-completion cm-hidden");
    popup_ = document_->AppendChild(std::move(popup));
    Rml::ElementPtr list = document_->CreateElement("div");
    list->SetClassNames("cm-completion-list tm-body tm-scroll");
    list_ = popup_->AppendChild(std::move(list));
    Rml::ElementPtr doc = document_->CreateElement("div");
    doc->SetClassNames("cm-completion-doc cm-hover tm-body tm-scroll cm-hidden");
    doc_ = popup_->AppendChild(std::move(doc));
    Rml::ElementPtr signature = document_->CreateElement("div");
    signature->SetClassNames("cm-signature tm-body cm-hidden");
    signature_ = document_->AppendChild(std::move(signature));

    const std::weak_ptr<char> alive = alive_;
    listen(
        document_, Rml::EventId::Keydown,
        [this, alive](Rml::Event& event) {
            if (!alive.expired() && onKey(event))
                event.StopPropagation();
        },
        true);
    // A click on a row inserts it; anywhere else outside the popup closes it
    listen(
        document_, Rml::EventId::Mousedown,
        [this, alive](Rml::Event& event) {
            if (alive.expired())
                return;
            for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
                if (e == popup_)
                    return;
            hide();
            hideSignature();
        },
        true);
    listen(list_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (e->HasAttribute("data-index")) {
                accept(e->GetAttribute<int>("data-index", 0));
                if (EditorTab* t = tab())
                    t->editor->focusEditor();
                return;
            }
    });
}

CodeCompletion::~CodeCompletion() { alive_.reset(); }

EditorTab* CodeCompletion::tab() const
{
    EditorTab* active = editors_.active();
    return active && active->path == path_ ? active : nullptr;
}

bool CodeCompletion::visible() const { return popup_ && !popup_->IsClassSet("cm-hidden"); }
bool CodeCompletion::signatureVisible() const { return signature_ && !signature_->IsClassSet("cm-hidden"); }

std::vector<std::string> CodeCompletion::shownLabels() const
{
    std::vector<std::string> out;
    if (visible())
        for (const CompletionMatch& m : matches_)
            out.push_back(items_.items[m.index].label);
    return out;
}

void CodeCompletion::hide()
{
    ++serial_; // an answer on its way doesn't show
    ++resolveSerial_;
    requesting_ = false;
    if (!visible())
        return;
    popup_->SetClass("cm-hidden", true);
    items_ = {};
    matches_.clear();
}

void CodeCompletion::hideSignature()
{
    ++signatureSerial_;
    activeSignature_ = nullptr;
    signatureText_.clear();
    signatureCaret_ = std::size_t(-1);
    if (signatureVisible())
        signature_->SetClass("cm-hidden", true);
}

void CodeCompletion::tabChanged()
{
    EditorTab* active = editors_.active();
    if (!active || active->path != path_)
        hide();
    if (!active || active->path != signaturePath_)
        hideSignature();
    if (session_ && (!active || active->path != session_->path))
        session_.reset();
}

// --- Asking ---

void CodeCompletion::complete()
{
    if (EditorTab* active = editors_.active())
        request(*active, {true, {}});
}

void CodeCompletion::parameterInfo()
{
    if (EditorTab* active = editors_.active())
        requestSignature(*active, 1, {});
}

void CodeCompletion::request(EditorTab& tab, Request how)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("completionProvider")) {
        if (how.explicitly && onMessage)
            onMessage("No language server completes " + tab.language + " files");
        return;
    }
    EditorElement* editor = tab.editor;
    if (editor->model().selections().size() != 1)
        return;
    const std::size_t caret = editor->caret();
    const std::size_t start = wordStart(editor->buffer(), caret);
    const int serial = ++serial_;
    requesting_ = true;
    path_ = tab.path;
    if (!visible())
        start_ = start; // what's typed while waiting filters against it
    const LspPosition position = toLspPosition(editor->buffer(), caret, client->utf8());
    Json context = {{"triggerKind", how.triggerCharacter.empty() ? 1 : 2}};
    if (!how.triggerCharacter.empty())
        context["triggerCharacter"] = how.triggerCharacter;
    const std::weak_ptr<char> alive = alive_;
    const fs::path path = tab.path;
    const bool explicitly = how.explicitly;
    client->request(
        "textDocument/completion",
        {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
         {"position", {{"line", position.line}, {"character", position.character}}},
         {"context", context}},
        [this, alive, serial, path, start, explicitly](const Json& result) {
            CompletionList list = parseCompletionList(result);
            app_.post([this, alive, serial, path, start, explicitly, list = std::move(list)]() mutable {
                if (alive.expired() || serial != serial_)
                    return;
                requesting_ = false;
                EditorTab* active = editors_.active();
                if (!active || active->path != path)
                    return;
                show(*active, std::move(list), start, explicitly);
            });
        },
        [this, alive, serial](const Json&) {
            app_.post([this, alive, serial] {
                if (!alive.expired() && serial == serial_)
                    requesting_ = false;
            });
        });
}

void CodeCompletion::show(EditorTab& tab, CompletionList list, std::size_t start, bool explicitly)
{
    // A new list for the same name keeps the chosen item if it's still there
    std::string chosen;
    if (visible() && selected_ >= 0 && selected_ < int(matches_.size()))
        chosen = items_.items[matches_[selected_].index].label;
    items_ = std::move(list);
    start_ = start;
    explicitly_ = explicitly;
    path_ = tab.path;
    const std::optional<std::string> typed = prefix(tab);
    if (!typed || items_.items.empty()) {
        if (explicitly && onMessage && typed)
            onMessage("No suggestions");
        hide();
        return;
    }
    filtered_ = *typed;
    matches_ = filterCompletions(items_.items, filtered_);
    if (matches_.empty()) {
        hide();
        return;
    }
    selected_ = 0;
    for (int i = 0; i < int(matches_.size()) && !chosen.empty(); ++i)
        if (items_.items[matches_[i].index].label == chosen)
            selected_ = i;
    popup_->SetClass("cm-hidden", false);
    render();
    place(tab);
}

std::optional<std::string> CodeCompletion::prefix(const EditorTab& tab) const
{
    const EditorElement* editor = tab.editor;
    const std::size_t caret = editor->caret();
    const TextBuffer& buffer = editor->buffer();
    if (editor->model().selections().size() != 1 || editor->model().hasSelection() || caret < start_ ||
        start_ > buffer.length() || buffer.lineOf(caret) != buffer.lineOf(start_))
        return std::nullopt;
    std::string text = buffer.text(start_, caret - start_);
    for (char c : text)
        if (!wordChar(c))
            return std::nullopt;
    return text;
}

void CodeCompletion::refilter(EditorTab& tab)
{
    const std::optional<std::string> typed = prefix(tab);
    if (!typed) {
        hide();
        return;
    }
    if (*typed == filtered_)
        return;
    // Typing past what an incomplete list covered: ask again (the list stays until the answer comes)
    if (items_.incomplete && typed->size() > filtered_.size()) {
        filtered_ = *typed;
        request(tab, {explicitly_, {}});
    }
    filtered_ = *typed;
    std::string chosen;
    if (selected_ >= 0 && selected_ < int(matches_.size()))
        chosen = items_.items[matches_[selected_].index].label;
    matches_ = filterCompletions(items_.items, filtered_);
    if (matches_.empty()) {
        if (!requesting_)
            hide();
        else
            popup_->SetClass("cm-hidden", true);
        return;
    }
    selected_ = 0;
    popup_->SetClass("cm-hidden", false);
    render();
    place(tab);
}

// --- Showing ---

void CodeCompletion::render()
{
    std::string rml;
    const std::size_t rows = std::min(matches_.size(), maxRows);
    for (std::size_t i = 0; i < rows; ++i) {
        const CompletionMatch& match = matches_[i];
        const CompletionItem& item = items_.items[match.index];
        const KindStyle style = styleOf(item.kind);
        rml += "<div class=\"cm-completion-row" + std::string(int(i) == selected_ ? " cm-selected" : "") +
               (item.deprecated ? " cm-deprecated" : "") + "\" data-index=\"" + std::to_string(i) + "\">";
        rml += "<span class=\"cm-kind " + std::string(style.tone) + " tm-caption\">" + style.letter + "</span>";
        rml += "<span class=\"cm-completion-label\">" + highlightPositions(item.label, match.positions) + "</span>";
        if (!item.detail.empty())
            rml += "<span class=\"cm-completion-detail tm-caption\">" + escapeRml(item.detail) + "</span>";
        rml += "</div>";
    }
    list_->SetInnerRML(rml);
    renderSelection();
}

void CodeCompletion::renderSelection()
{
    for (int i = 0; i < list_->GetNumChildren(); ++i) {
        Rml::Element* row = list_->GetChild(i);
        row->SetClass("cm-selected", i == selected_);
        if (i == selected_)
            row->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
    }
    renderDocumentation();
}

void CodeCompletion::renderDocumentation()
{
    if (selected_ < 0 || selected_ >= int(matches_.size())) {
        doc_->SetClass("cm-hidden", true);
        return;
    }
    CompletionItem& item = items_.items[matches_[selected_].index];
    // Ask for the rest of an item that came without documentation
    EditorTab* t = tab();
    LspClient* client = t ? servers_.clientFor(*t) : nullptr;
    if (item.documentation.empty() && client && client->capabilities().contains("completionProvider") &&
        client->capabilities()["completionProvider"].value("resolveProvider", false) && !item.raw.is_null() &&
        !item.raw.value("codeman.resolved", false)) {
        item.raw["codeman.resolved"] = true;
        Json raw = item.raw;
        raw.erase("codeman.resolved");
        const int serial = ++resolveSerial_;
        const std::size_t index = matches_[selected_].index;
        const std::weak_ptr<char> alive = alive_;
        client->request("completionItem/resolve", std::move(raw), [this, alive, serial, index](const Json& result) {
            app_.post([this, alive, serial, index, result] {
                if (alive.expired() || serial != resolveSerial_ || index >= items_.items.size())
                    return;
                mergeResolved(items_.items[index], result);
                renderDocumentation();
            });
        });
    }
    std::string markdown;
    if (!item.documentation.empty())
        markdown = item.documentation;
    if (markdown.empty()) {
        doc_->SetClass("cm-hidden", true);
        return;
    }
    doc_->SetInnerRML(markdownToRml(markdown));
    doc_->SetClass("cm-hidden", false);
    doc_->SetScrollTop(0);
}

void CodeCompletion::place(EditorTab& tab)
{
    EditorElement* editor = tab.editor;
    document_->UpdateDocument();
    const Rml::Vector2f at = editor->pointOf(std::min(start_, editor->buffer().length()));
    const Rml::Vector2f size = popup_->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::Vector2f window = document_->GetBox().GetSize(Rml::BoxArea::Border);
    const float gap = 2.f * document_->GetContext()->GetDensityIndependentPixelRatio();
    const float x = std::clamp(at.x - 24.f * document_->GetContext()->GetDensityIndependentPixelRatio(), gap,
                               std::max(gap, window.x - size.x - gap));
    float y = at.y + editor->lineHeight() + gap;
    if (y + size.y > window.y - gap && at.y - size.y - gap > gap)
        y = at.y - size.y - gap;
    popup_->SetProperty("left", px(x));
    popup_->SetProperty("top", px(y));
    if (signatureVisible())
        placeSignature(tab);
}

void CodeCompletion::select(int index)
{
    if (matches_.empty())
        return;
    const int count = int(std::min(matches_.size(), maxRows));
    selected_ = ((index % count) + count) % count; // wraps, as IntelliJ does
    renderSelection();
}

// --- Inserting ---

void CodeCompletion::accept(int index, bool replaceWord)
{
    EditorTab* t = tab();
    if (!t || index < 0 || index >= int(matches_.size())) {
        hide();
        return;
    }
    const CompletionItem item = items_.items[matches_[index].index];
    hide();
    EditorElement* editor = t->editor;
    const TextBuffer& buffer = editor->buffer();
    const bool utf8 = servers_.utf8(t->path);
    const std::size_t caret = editor->caret();

    std::size_t from = std::min(start_, caret), to = caret;
    if (item.textEdit) {
        // The edit's range is from when the server answered; what's been typed since is replaced too
        from = std::min(fromLspPosition(buffer, item.textEdit->range.start, utf8), caret);
        to = std::max(fromLspPosition(buffer, item.textEdit->range.end, utf8), caret);
    }
    if (replaceWord)
        to = std::max(to, wordEnd(buffer, caret));
    const Snippet snippet = item.snippet ? expandSnippet(item.text()) : Snippet{item.text(), {{item.text().size(), item.text().size()}}};

    std::vector<TextEdit> edits{{from, to, snippet.text}};
    long shift = 0;
    for (const LspTextEdit& extra : item.additionalTextEdits) {
        const std::size_t a = fromLspPosition(buffer, extra.range.start, utf8);
        const std::size_t b = std::max(a, fromLspPosition(buffer, extra.range.end, utf8));
        if (b <= from) {
            edits.push_back({a, b, extra.newText});
            shift += long(extra.newText.size()) - long(b - a);
        } else if (a >= to) {
            edits.push_back({a, b, extra.newText});
        }
    }
    const std::size_t at = std::size_t(long(from) + shift);
    const auto first = snippet.stops.front();
    Selection after;
    after.anchor = at + first.first;
    after.caret = at + first.second;

    applying_ = true;
    editor->run([&](EditModel& m) {
        m.breakUndoGroup();
        m.apply(edits, {after});
        m.breakUndoGroup();
    });
    applying_ = false;

    session_.reset();
    if (snippet.stops.size() > 1) {
        Session session{t->path, {}, 0, {at, at + snippet.text.size()}};
        for (std::size_t i = 1; i < snippet.stops.size(); ++i)
            session.stops.push_back({at + snippet.stops[i].first, at + snippet.stops[i].second});
        session_ = std::move(session);
    }
    // A call: show its parameters
    if (snippet.text.find('(') != std::string::npos)
        wantSignature_ = true;
}

bool CodeCompletion::nextStop(int direction)
{
    EditorTab* active = editors_.active();
    if (!session_ || !active || active->path != session_->path || direction < 0)
        return false;
    if (session_->next >= session_->stops.size()) {
        session_.reset();
        return false;
    }
    const auto [from, to] = session_->stops[session_->next++];
    const std::size_t length = active->editor->buffer().length();
    active->editor->select(std::min(from, length), std::min(to, length));
    if (session_->next >= session_->stops.size())
        session_.reset(); // the last stop: Tab is Tab again
    return true;
}

// --- Keys and typing ---

bool CodeCompletion::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    EditorTab* active = editors_.active();
    if (!active)
        return false;
    // Only keys meant for the editor
    bool inEditor = false;
    for (Rml::Element* e = event.GetTargetElement(); e && !inEditor; e = e->GetParentNode())
        inEditor = e == active->editor;
    if (!inEditor)
        return false;
    const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
    const bool ctrl = event.GetParameter<int>("ctrl_key", 0) != 0;
    const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
    const bool meta = event.GetParameter<int>("meta_key", 0) != 0;
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool plain = !ctrl && !alt && !meta;

    if (visible() && tab() == active && plain) {
        const int page = 8;
        switch (key) {
        case KI_UP: if (!shift) { select(selected_ - 1); return true; } break;
        case KI_DOWN: if (!shift) { select(selected_ + 1); return true; } break;
        case KI_PRIOR: select(std::max(0, selected_ - page)); return true;
        case KI_NEXT: select(std::min(int(std::min(matches_.size(), maxRows)) - 1, selected_ + page)); return true;
        case KI_RETURN:
        case KI_NUMPADENTER: if (!shift) { accept(selected_, false); return true; } break;
        case KI_TAB: if (!shift) { accept(selected_, true); return true; } break;
        case KI_ESCAPE: hide(); return true;
        default: break;
        }
    }
    if (key == KI_ESCAPE && plain && signatureVisible()) {
        hideSignature();
        return true;
    }
    if (key == KI_TAB && plain && !shift && session_ && !active->editor->readOnly())
        return nextStop(1);
    if (key == KI_ESCAPE && session_)
        session_.reset(); // and the editor collapses the selection
    return false;
}

void CodeCompletion::textChanged(EditorTab& tab, const TextChange& change)
{
    if (session_ && session_->path == tab.path) {
        for (auto& stop : session_->stops)
            shiftRange(stop, change.offset, change.removed.size(), change.inserted.size());
        shiftRange(session_->span, change.offset, change.removed.size(), change.inserted.size());
    }
    if (applying_)
        return;
    // One character typed (a code point; IME text and pastes are longer)
    const std::string& in = change.inserted;
    const bool oneCharacter =
        !in.empty() && in.size() <= 4 && (in.size() == 1 || (static_cast<unsigned char>(in[0]) >= 0xC0 &&
                                                              std::all_of(in.begin() + 1, in.end(), [](char c) {
                                                                  return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
                                                              })));
    if (change.removed.empty() && oneCharacter && &tab == editors_.active()) {
        typedPath_ = tab.path;
        typed_ = in;
    } else {
        typed_.clear();
    }
}

void CodeCompletion::afterFrame()
{
    EditorTab* active = editors_.active();
    if (!active) {
        hide();
        hideSignature();
        return;
    }
    // A snippet session ends when the caret leaves its text
    if (session_) {
        const std::size_t caret = active->editor->caret();
        if (session_->path != active->path || caret < session_->span.first || caret > session_->span.second)
            session_.reset();
    }

    const std::string typed = std::exchange(typed_, {});
    const bool typedHere = !typed.empty() && typedPath_ == active->path && !active->editor->readOnly();
    LspClient* client = typedHere || wantSignature_ ? servers_.clientFor(*active) : nullptr;

    if (visible() || requesting_) {
        if (EditorTab* t = tab())
            refilter(*t);
        else
            hide();
    }

    if (typedHere && client) {
        const char c = typed.size() == 1 ? typed[0] : 'x';
        if (client->supports("completionProvider") && isTrigger(*client, "completionProvider", "triggerCharacters", typed)) {
            hide();
            request(*active, {false, typed});
        } else if (wordChar(c) && !visible() && !requesting_) {
            // The first letter of a name
            request(*active, {false, {}});
        } else if (!wordChar(c)) {
            hide();
        }
        if (client->supports("signatureHelpProvider")) {
            if (isTrigger(*client, "signatureHelpProvider", "triggerCharacters", typed))
                requestSignature(*active, 2, typed);
            else if (signatureVisible())
                requestSignature(*active, isTrigger(*client, "signatureHelpProvider", "retriggerCharacters", typed) ? 2 : 3,
                                 typed);
        }
    }
    if (std::exchange(wantSignature_, false) && client && client->supports("signatureHelpProvider"))
        requestSignature(*active, 1, {});

    // Parameter info follows the caret (into the next argument, or out of the call)
    if (signatureVisible()) {
        if (active->path != signaturePath_)
            hideSignature();
        else if (active->editor->caret() != signatureCaret_ && typed.empty())
            requestSignature(*active, 3, {});
    }
}

// --- Parameter info ---

void CodeCompletion::requestSignature(EditorTab& tab, int triggerKind, const std::string& triggerCharacter)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("signatureHelpProvider")) {
        if (triggerKind == 1 && onMessage && !client)
            onMessage("No language server for " + tab.language + " files");
        return;
    }
    EditorElement* editor = tab.editor;
    const std::size_t caret = editor->caret();
    signatureCaret_ = caret;
    signaturePath_ = tab.path;
    const int serial = ++signatureSerial_;
    const LspPosition position = toLspPosition(editor->buffer(), caret, client->utf8());
    Json context = {{"triggerKind", triggerKind}, {"isRetrigger", signatureVisible()}};
    if (!triggerCharacter.empty())
        context["triggerCharacter"] = triggerCharacter;
    if (signatureVisible() && !activeSignature_.is_null())
        context["activeSignatureHelp"] = activeSignature_;
    const std::weak_ptr<char> alive = alive_;
    const fs::path path = tab.path;
    client->request(
        "textDocument/signatureHelp",
        {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
         {"position", {{"line", position.line}, {"character", position.character}}},
         {"context", context}},
        [this, alive, serial, path](const Json& result) {
            std::optional<SignatureHelp> help = parseSignatureHelp(result);
            app_.post([this, alive, serial, path, help = std::move(help), result] {
                if (alive.expired() || serial != signatureSerial_)
                    return;
                EditorTab* active = editors_.active();
                if (!help || !active || active->path != path) {
                    hideSignature();
                    return;
                }
                activeSignature_ = result;
                showSignature(*active, *help);
            });
        });
}

void CodeCompletion::showSignature(EditorTab& tab, const SignatureHelp& help)
{
    const SignatureHelp::Signature& s = help.signatures[std::size_t(help.activeSignature)];
    std::string rml;
    if (help.signatures.size() > 1)
        rml += "<span class=\"cm-signature-count tm-caption\">" + std::to_string(help.activeSignature + 1) + "/" +
               std::to_string(help.signatures.size()) + "</span>";
    rml += "<span class=\"cm-hover-mono cm-signature-label\">";
    std::size_t from = 0, to = 0;
    if (help.activeParameter >= 0 && help.activeParameter < int(s.parameters.size()))
        std::tie(from, to) = s.parameters[std::size_t(help.activeParameter)];
    if (to > from) {
        rml += escapeRml(s.label.substr(0, from)) + "<span class=\"cm-signature-active\">" +
               escapeRml(s.label.substr(from, to - from)) + "</span>" + escapeRml(s.label.substr(to));
        signatureText_ = s.label.substr(0, from) + "[" + s.label.substr(from, to - from) + "]" + s.label.substr(to);
    } else {
        rml += escapeRml(s.label);
        signatureText_ = s.label;
    }
    rml += "</span>";
    if (!s.documentation.empty()) {
        // The first paragraph is enough here
        std::string first = s.documentation.substr(0, s.documentation.find("\n\n"));
        std::replace(first.begin(), first.end(), '\n', ' ');
        rml += "<div class=\"cm-signature-doc tm-caption\">" + escapeRml(markdownToPlainText(first)) + "</div>";
    }
    signature_->SetInnerRML(rml);
    signature_->SetClass("cm-hidden", false);
    placeSignature(tab);
}

void CodeCompletion::placeSignature(EditorTab& tab)
{
    EditorElement* editor = tab.editor;
    document_->UpdateDocument();
    const std::size_t caret = std::min(signatureCaret_, editor->buffer().length());
    const Rml::Vector2f at = editor->pointOf(caret);
    const Rml::Vector2f size = signature_->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::Vector2f window = document_->GetBox().GetSize(Rml::BoxArea::Border);
    const float dp = document_->GetContext()->GetDensityIndependentPixelRatio();
    const float x = std::clamp(at.x - 24.f * dp, 2.f * dp, std::max(2.f * dp, window.x - size.x - 2.f * dp));
    // Above the line, where completion (below it) doesn't cover it
    float y = at.y - size.y - 2.f * dp;
    if (y < 2.f * dp)
        y = at.y + editor->lineHeight() + 2.f * dp + (visible() ? popup_->GetBox().GetSize(Rml::BoxArea::Border).y : 0.f);
    signature_->SetProperty("left", px(x));
    signature_->SetProperty("top", px(y));
}

} // namespace cm
