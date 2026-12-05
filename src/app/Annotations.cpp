#include "Annotations.hpp"

#include "EditorArea.hpp"
#include "LanguageServers.hpp"
#include "core/Settings.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"

#include <tmui/App.hpp>

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

constexpr auto pause = std::chrono::milliseconds(250);
/** Lines around the screen that inlay hints are asked for */
constexpr std::size_t margin = 100;
/** Past this many lines a file gets neither: the server's answers get big, and are decoded on the UI thread */
constexpr std::size_t maxLines = 50'000;

} // namespace

Annotations::Annotations(tmui::App& app, EditorArea& editors, LanguageServers& servers, Settings& settings)
    : app_(app), editors_(editors), servers_(servers), settings_(settings)
{
    settingsChanged();
}

Annotations::~Annotations() { alive_.reset(); }

bool Annotations::busy() const
{
    for (const auto& [path, state] : states_)
        if (state.semanticOut || state.inlayOut)
            return true;
    return false;
}

void Annotations::settingsChanged()
{
    const bool semantic = settings_.get("editor.semanticHighlighting", true);
    const bool inlays = settings_.get("editor.inlayHints", true);
    for (int g = 0; g < editors_.groupCount(); ++g)
        for (EditorTab* tab : editors_.tabs(g)) {
            if (!semantic && semanticOn_)
                tab->editor->setSemanticTokens({}, {});
            if (!inlays && inlaysOn_)
                tab->editor->setInlayHints({});
        }
    // Turned back on: ask again
    for (auto& [path, state] : states_) {
        if (semantic && !semanticOn_)
            state.semanticVersion = 0;
        if (inlays && !inlaysOn_)
            state.inlayVersion = 0;
    }
    semanticOn_ = semantic;
    inlaysOn_ = inlays;
}

void Annotations::afterFrame()
{
    if (!semanticOn_ && !inlaysOn_)
        return;
    const auto now = Clock::now();
    // The tab on screen in each group
    std::vector<EditorTab*> shown;
    for (int g = 0; g < editors_.groupCount(); ++g) {
        const std::vector<EditorTab*> tabs = editors_.tabs(g);
        const int index = editors_.activeIndex(g);
        if (index >= 0 && index < int(tabs.size()))
            shown.push_back(tabs[std::size_t(index)]);
    }
    for (EditorTab* tab : shown)
        update(*tab, states_[tab->path], now);
    // Forget closed tabs
    for (auto it = states_.begin(); it != states_.end();)
        it = editors_.find(it->first) ? std::next(it) : states_.erase(it);
}

void Annotations::update(EditorTab& tab, State& state, Clock::time_point now)
{
    const std::uint64_t version = tab.editor->buffer().version() + 1; // never 0
    if (version != state.seen) {
        // A tab seen for the first time asks at once; after that, once typing pauses
        state.changedAt = state.seen == 0 ? now - pause : now;
        state.seen = version;
    }
    if (now - state.changedAt < pause || tab.editor->buffer().lineCount() > maxLines)
        return;
    LspClient* client = servers_.clientFor(tab);
    if (!client)
        return;
    if (semanticOn_ && state.semanticVersion != version && !state.semanticOut && client->supports("semanticTokensProvider"))
        requestSemantic(tab, state);
    if (inlaysOn_ && !state.inlayOut && client->supports("inlayHintProvider")) {
        const auto [first, last] = tab.editor->visibleLines();
        const bool covered = first >= state.inlayFirst && last <= state.inlayLast;
        if (state.inlayVersion != version || !covered)
            requestInlays(tab, state, first > margin ? first - margin : 0, last + margin);
    }
}

void Annotations::requestSemantic(EditorTab& tab, State& state)
{
    LspClient* client = servers_.clientFor(tab);
    const Json provider = client->capabilities().value("semanticTokensProvider", Json());
    const bool full = provider.is_object() && provider.contains("full") &&
                      !(provider["full"].is_boolean() && !provider["full"].get<bool>());
    if (!full)
        return;
    const SemanticLegend legend = parseLegend(provider);
    const bool utf8 = client->utf8();
    const std::uint64_t version = state.seen;
    state.semanticVersion = version;
    state.semanticOut = true;
    const int serial = ++state.semanticSerial;
    const fs::path path = tab.path;
    const std::weak_ptr<char> alive = alive_;
    auto finish = [this, alive, path, serial](std::function<void(EditorTab&, State&)> work) {
        app_.post([this, alive, path, serial, work = std::move(work)] {
            if (alive.expired())
                return;
            auto it = states_.find(path);
            if (it == states_.end() || it->second.semanticSerial != serial)
                return;
            it->second.semanticOut = false;
            if (EditorTab* tab = editors_.find(path))
                work(*tab, it->second);
        });
    };
    client->request(
        "textDocument/semanticTokens/full", {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}}},
        [finish, legend, utf8, version](const Json& result) {
            std::vector<SemanticToken> tokens = decodeSemanticTokens(result);
            finish([tokens = std::move(tokens), legend, utf8, version](EditorTab& tab, State& state) {
                EditorElement* editor = tab.editor;
                if (editor->buffer().version() + 1 != version) {
                    state.semanticVersion = 0; // the text moved on: ask again once typing pauses
                    return;
                }
                const TextBuffer& buffer = editor->buffer();
                std::vector<std::string> kinds;
                std::map<std::string, std::uint16_t> kindIndex;
                std::vector<EditorElement::SemanticSpan> spans;
                spans.reserve(tokens.size());
                std::size_t cachedLine = std::size_t(-1);
                std::string lineText;
                std::size_t lastEnd = 0;
                for (const SemanticToken& t : tokens) {
                    if (t.type < 0 || std::size_t(t.type) >= legend.types.size() || std::size_t(t.line) >= buffer.lineCount())
                        continue;
                    const std::string capture = captureForToken(legend.types[std::size_t(t.type)], t.modifiers, legend);
                    if (capture.empty())
                        continue;
                    const std::size_t lineStart = buffer.lineStart(std::size_t(t.line));
                    const std::size_t lineEnd = buffer.lineEnd(std::size_t(t.line));
                    std::size_t start, end;
                    if (utf8) {
                        start = lineStart + std::size_t(t.character);
                        end = start + std::size_t(t.length);
                    } else {
                        if (cachedLine != std::size_t(t.line)) {
                            lineText = buffer.lineText(std::size_t(t.line));
                            cachedLine = std::size_t(t.line);
                        }
                        start = lineStart + bytesOfUtf16(lineText, t.character);
                        end = lineStart + bytesOfUtf16(lineText, t.character + t.length);
                    }
                    start = std::min(start, lineEnd);
                    end = std::min(end, lineEnd);
                    if (end <= start || start < lastEnd)
                        continue;
                    auto [it, added] = kindIndex.emplace(capture, std::uint16_t(kinds.size()));
                    if (added)
                        kinds.push_back(capture);
                    spans.push_back({start, end, it->second});
                    lastEnd = end;
                }
                editor->setSemanticTokens(std::move(spans), std::move(kinds));
            });
        },
        [finish](const Json&) { finish([](EditorTab&, State&) {}); });
}

void Annotations::requestInlays(EditorTab& tab, State& state, std::size_t first, std::size_t last)
{
    LspClient* client = servers_.clientFor(tab);
    const TextBuffer& buffer = tab.editor->buffer();
    last = std::min(last, buffer.lineCount() - 1);
    const bool utf8 = client->utf8();
    const LspPosition from = toLspPosition(buffer, buffer.lineStart(first), utf8);
    const LspPosition to = toLspPosition(buffer, buffer.lineEnd(last), utf8);
    const std::uint64_t version = state.seen;
    state.inlayVersion = version;
    state.inlayFirst = first;
    state.inlayLast = last;
    state.inlayOut = true;
    const int serial = ++state.inlaySerial;
    const fs::path path = tab.path;
    const std::weak_ptr<char> alive = alive_;
    auto finish = [this, alive, path, serial](std::function<void(EditorTab&, State&)> work) {
        app_.post([this, alive, path, serial, work = std::move(work)] {
            if (alive.expired())
                return;
            auto it = states_.find(path);
            if (it == states_.end() || it->second.inlaySerial != serial)
                return;
            it->second.inlayOut = false;
            if (EditorTab* tab = editors_.find(path))
                work(*tab, it->second);
        });
    };
    client->request(
        "textDocument/inlayHint",
        {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
         {"range",
          {{"start", {{"line", from.line}, {"character", from.character}}},
           {"end", {{"line", to.line}, {"character", to.character}}}}}},
        [finish, utf8, version](const Json& result) {
            std::vector<LspInlayHint> hints = parseInlayHints(result);
            finish([hints = std::move(hints), utf8, version](EditorTab& tab, State& state) {
                EditorElement* editor = tab.editor;
                if (editor->buffer().version() + 1 != version) {
                    state.inlayVersion = 0;
                    return;
                }
                std::vector<EditorElement::InlayHint> shown;
                shown.reserve(hints.size());
                for (const LspInlayHint& h : hints)
                    shown.push_back({fromLspPosition(editor->buffer(), h.position, utf8), h.label, h.kind == 2,
                                     h.paddingLeft, h.paddingRight});
                std::stable_sort(shown.begin(), shown.end(),
                                 [](const EditorElement::InlayHint& a, const EditorElement::InlayHint& b) { return a.offset < b.offset; });
                editor->setInlayHints(std::move(shown));
            });
        },
        [finish](const Json&) { finish([](EditorTab&, State&) {}); });
}

} // namespace cm
