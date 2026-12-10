#include "CodeInsight.hpp"

#include "EditorArea.hpp"
#include "LanguageServers.hpp"
#include "Timers.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"
#include "ui/Markdown.hpp"

#include <tmui/App.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

std::string px(float value) { return std::to_string(int(value)) + "px"; }

bool wordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80); }

/** The identifier around [offset]: [from, to) */
std::pair<std::size_t, std::size_t> wordAt(const TextBuffer& buffer, std::size_t offset)
{
    const std::size_t line = buffer.lineOf(offset);
    const std::size_t start = buffer.lineStart(line);
    const std::string text = buffer.lineText(line);
    std::size_t from = offset - start, to = from;
    while (from > 0 && wordChar(text[from - 1]))
        --from;
    while (to < text.size() && wordChar(text[to]))
        ++to;
    return {start + from, start + to};
}

} // namespace

CodeInsight::CodeInsight(tmui::App& app, Timers& timers, Rml::ElementDocument* document, EditorArea& editors,
                         LanguageServers& servers)
    : app_(app), timers_(timers), document_(document), editors_(editors), servers_(servers)
{
    Rml::ElementPtr popup = document_->CreateElement("div");
    popup->SetClassNames("cm-hover tm-body tm-scroll cm-hidden");
    popup_ = document_->AppendChild(std::move(popup));

    const std::weak_ptr<char> alive = alive_;
    listen(document_, Rml::EventId::Mousemove, [this, alive](Rml::Event& event) {
        if (!alive.expired())
            onMouseMove(event.GetTargetElement(), event.GetParameter<float>("mouse_x", 0.f),
                        event.GetParameter<float>("mouse_y", 0.f));
    });
    // Keys, clicks and scrolling put the popup away, before anything else sees them (Ctrl+Q's own key included: it
    // asks again after)
    for (Rml::EventId id : {Rml::EventId::Keydown, Rml::EventId::Mousedown, Rml::EventId::Mousescroll})
        listen(
            document_, id,
            [this, alive](Rml::Event& event) {
                if (alive.expired())
                    return;
                if (event.GetId() == Rml::EventId::Mousescroll || event.GetId() == Rml::EventId::Mousedown) {
                    // Scrolling or clicking inside the popup is reading it
                    for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
                        if (e == popup_)
                            return;
                }
                hideHover();
            },
            true);
}

CodeInsight::~CodeInsight()
{
    alive_.reset();
    timers_.cancel(timer_);
}

EditorTab* CodeInsight::tabOf(Rml::Element* element) const
{
    for (; element; element = element->GetParentNode())
        if (element->GetTagName() == "cm-editor")
            for (int g = 0; g < editors_.groupCount(); ++g)
                for (EditorTab* tab : editors_.tabs(g))
                    if (tab->editor == element)
                        return tab;
    return nullptr;
}

void CodeInsight::onMouseMove(Rml::Element* target, float x, float y)
{
    for (Rml::Element* e = target; e; e = e->GetParentNode())
        if (e == popup_)
            return; // reading the popup
    EditorTab* tab = tabOf(target);
    mouseTab_ = tab;
    mouseX_ = x;
    mouseY_ = y;
    const std::optional<std::size_t> offset = tab ? tab->editor->textOffsetAt({x, y}) : std::nullopt;
    // Still on the word the popup is for: keep it
    if (hoverVisible() && tab && tab == shownTab_ && offset) {
        const auto [from, to] = wordAt(tab->editor->buffer(), shownOffset_);
        if (*offset >= from && *offset < std::max(to, from + 1))
            return;
    }
    if (hoverVisible())
        hideHover();
    if (!offset) {
        timers_.cancel(timer_);
        timer_ = 0;
        return;
    }
    const std::weak_ptr<char> alive = alive_;
    timers_.restart(timer_, std::chrono::milliseconds(600), [this, alive, x, y] {
        if (alive.expired() || !mouseTab_ || mouseX_ != x || mouseY_ != y)
            return;
        // The tab may have closed since
        bool open = false;
        for (int g = 0; g < editors_.groupCount() && !open; ++g)
            for (EditorTab* t : editors_.tabs(g))
                open = open || t == mouseTab_;
        if (!open)
            return;
        if (const auto at = mouseTab_->editor->textOffsetAt({x, y}))
            hover(*mouseTab_, *at);
    });
}

void CodeInsight::hoverAtCaret()
{
    if (EditorTab* tab = editors_.active())
        hover(*tab, tab->editor->caret());
}

void CodeInsight::hover(EditorTab& tab, std::size_t offset)
{
    const int serial = ++requestSerial_;
    if (debugHover) {
        const fs::path path = tab.path;
        const std::weak_ptr<char> alive = alive_;
        const bool asked = debugHover(tab, offset, [this, alive, serial, path, offset](const std::string& markdown) {
            if (alive.expired() || serial != requestSerial_)
                return;
            EditorTab* tab = editors_.find(path);
            if (!tab)
                return;
            if (markdown.empty())
                serverHover(*tab, offset, serial);
            else
                showHover(*tab, offset, markdown);
        });
        if (asked)
            return;
    }
    serverHover(tab, offset, serial);
}

void CodeInsight::caretMoved()
{
    const std::weak_ptr<char> alive = alive_;
    // After the caret rests a moment, so moving through the text doesn't send a request per key
    timers_.restart(occurrenceTimer_, std::chrono::milliseconds(150), [this, alive] {
        if (!alive.expired())
            requestOccurrences();
    });
}

void CodeInsight::requestOccurrences()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    EditorElement* editor = tab->editor;
    LspClient* client = servers_.clientFor(*tab);
    const auto& selections = editor->model().selections();
    if (!client || !client->supports("documentHighlightProvider") || selections.size() != 1 || !selections.front().empty())
        return;
    const fs::path path = tab->path;
    const std::uint64_t version = editor->buffer().version();
    const bool utf8 = client->utf8();
    const LspPosition position = toLspPosition(editor->buffer(), selections.front().caret, utf8);
    const int serial = ++occurrenceSerial_;
    const std::weak_ptr<char> alive = alive_;
    Json request = {{"textDocument", {{"uri", LanguageServers::uriOf(*tab)}}},
                    {"position", {{"line", position.line}, {"character", position.character}}}};
    client->request("textDocument/documentHighlight", std::move(request),
                    [this, alive, serial, path, version, utf8](const Json& result) {
        std::vector<std::pair<LspPosition, LspPosition>> ranges;
        if (result.is_array())
            for (const Json& item : result) {
                const Json range = item.is_object() ? item.value("range", Json()) : Json();
                if (!range.is_object() || !range.contains("start") || !range.contains("end"))
                    continue;
                auto at = [](const Json& p) {
                    return LspPosition{p.value("line", 0), p.value("character", 0)};
                };
                try {
                    ranges.emplace_back(at(range["start"]), at(range["end"]));
                } catch (const Json::exception&) {
                }
            }
        app_.post([this, alive, serial, path, version, utf8, ranges = std::move(ranges)] {
            if (alive.expired() || serial != occurrenceSerial_)
                return;
            EditorTab* tab = editors_.find(path);
            if (!tab || tab->editor->buffer().version() != version)
                return; // the text changed since: the next request answers for it
            const TextBuffer& buffer = tab->editor->buffer();
            std::vector<std::pair<std::size_t, std::size_t>> offsets;
            for (const auto& [start, end] : ranges)
                offsets.emplace_back(fromLspPosition(buffer, start, utf8), fromLspPosition(buffer, end, utf8));
            tab->editor->setOccurrences(std::move(offsets), version);
        });
    });
}

void CodeInsight::serverHover(EditorTab& tab, std::size_t offset, int serial)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("hoverProvider"))
        return;
    const fs::path path = tab.path;
    const std::weak_ptr<char> alive = alive_;
    const LspPosition position = toLspPosition(tab.editor->buffer(), offset, client->utf8());
    Json request = {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
                    {"position", {{"line", position.line}, {"character", position.character}}}};
    client->request("textDocument/hover", std::move(request), [this, alive, serial, path, offset](const Json& result) {
        std::string markdown = result.is_object() ? lspMarkupToMarkdown(result.value("contents", Json())) : std::string();
        app_.post([this, alive, serial, path, offset, markdown = std::move(markdown)] {
            if (alive.expired() || serial != requestSerial_ || markdown.empty())
                return;
            if (EditorTab* tab = editors_.find(path))
                showHover(*tab, offset, markdown);
        });
    });
}

void CodeInsight::showHover(EditorTab& tab, std::size_t offset, const std::string& markdown)
{
    EditorElement* editor = tab.editor;
    const auto [from, to] = wordAt(editor->buffer(), offset);
    popup_->SetInnerRML(markdownToRml(markdown));
    popup_->SetClass("cm-hidden", false);
    popup_->SetScrollTop(0);
    hoverText_ = markdownToPlainText(markdown);
    shownTab_ = &tab;
    shownOffset_ = offset;
    document_->UpdateDocument();
    // Below the line, from the start of the word; above it if there's no room below
    const Rml::Vector2f at = editor->pointOf(from);
    const Rml::Vector2f size = popup_->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::Vector2f window = document_->GetBox().GetSize(Rml::BoxArea::Border);
    const float gap = 4.f * document_->GetContext()->GetDensityIndependentPixelRatio();
    float x = std::clamp(at.x, gap, std::max(gap, window.x - size.x - gap));
    float y = at.y + editor->lineHeight() + gap;
    if (y + size.y > window.y - gap && at.y - size.y - gap > gap)
        y = at.y - size.y - gap;
    popup_->SetProperty("left", px(x));
    popup_->SetProperty("top", px(y));
}

void CodeInsight::hideHover()
{
    ++requestSerial_; // an answer still on its way doesn't show
    timers_.cancel(timer_);
    timer_ = 0;
    if (!hoverVisible())
        return;
    popup_->SetClass("cm-hidden", true);
    shownTab_ = nullptr;
    shownOffset_ = std::size_t(-1);
}

bool CodeInsight::hoverVisible() const { return popup_ && !popup_->IsClassSet("cm-hidden"); }

bool CodeInsight::gotoDefinition(EditorTab& tab, std::size_t offset)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("definitionProvider"))
        return false;
    const bool utf8 = client->utf8();
    const LspPosition position = toLspPosition(tab.editor->buffer(), offset, utf8);
    const std::weak_ptr<char> alive = alive_;
    // Its own count: a mouse move that hides a hover doesn't drop this
    const int serial = ++definitionSerial_;
    client->request(
        "textDocument/definition",
        {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
         {"position", {{"line", position.line}, {"character", position.character}}}},
        [this, alive, utf8, serial](const Json& result) {
            // A Location, a list of them, or LocationLinks: the first one
            Json first = result.is_array() ? (result.empty() ? Json() : result[0]) : result;
            std::string uri;
            Json range;
            if (first.is_object()) {
                if (first.contains("targetUri")) {
                    uri = first.value("targetUri", "");
                    range = first.contains("targetSelectionRange") ? first["targetSelectionRange"] : first.value("targetRange", Json());
                } else {
                    uri = first.value("uri", "");
                    range = first.value("range", Json());
                }
            }
            const std::string path = LspClient::uriPath(uri);
            LspPosition at;
            if (range.is_object() && range.contains("start"))
                at = {range["start"].value("line", 0), range["start"].value("character", 0)};
            app_.post([this, alive, utf8, serial, path, at] {
                if (alive.expired() || serial != definitionSerial_)
                    return;
                if (path.empty()) {
                    if (onMessage)
                        onMessage("No definition found");
                } else if (onNavigate) {
                    onNavigate(path, at, utf8);
                }
            });
        },
        [this, alive](const Json& error) {
            const std::string message = error.value("message", "the server couldn't say");
            app_.post([this, alive, message] {
                if (!alive.expired() && onMessage)
                    onMessage("Couldn't find the definition: " + message);
            });
        });
    return true;
}

} // namespace cm
