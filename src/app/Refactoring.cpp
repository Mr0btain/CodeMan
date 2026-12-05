#include "Refactoring.hpp"

#include "EditorArea.hpp"
#include "LanguageServers.hpp"
#include "core/Settings.hpp"
#include "core/TextBuffer.hpp"
#include "core/TextFile.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"

#include <tmui/App.hpp>
#include <tmui/components/Dialog.hpp>
#include <tmui/components/Menu.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <cctype>
#include <map>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

bool wordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80); }

std::string wordAt(const TextBuffer& buffer, std::size_t offset)
{
    const std::size_t line = buffer.lineOf(offset);
    const std::size_t start = buffer.lineStart(line);
    const std::string text = buffer.lineText(line);
    std::size_t from = std::min(offset - start, text.size()), to = from;
    while (from > 0 && wordChar(text[from - 1]))
        --from;
    while (to < text.size() && wordChar(text[to]))
        ++to;
    return text.substr(from, to - from);
}

std::string px(float value) { return std::to_string(int(value)) + "px"; }

std::string plural(std::size_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

Json rangeJson(LspPosition a, LspPosition b)
{
    return {{"start", {{"line", a.line}, {"character", a.character}}}, {"end", {{"line", b.line}, {"character", b.character}}}};
}

/** A diagnostic as the server sent it, near enough for it to match its own (range, message, source, code) */
Json diagnosticJson(const Diagnostic& d)
{
    Json j = {{"range", rangeJson(d.start, d.end)}, {"severity", d.severity}, {"message", d.message}};
    if (!d.source.empty())
        j["source"] = d.source;
    if (!d.code.empty())
        j["code"] = d.code;
    return j;
}

const std::vector<std::string> headerExtensions = {".h", ".hpp", ".hh", ".hxx", ".h++", ".inl", ".cuh"};
const std::vector<std::string> sourceExtensions = {".cpp", ".cc", ".cxx", ".c++", ".c", ".mm", ".m", ".cu"};

/** The file with the same name and the other kind of extension, beside [path] */
fs::path counterpart(const fs::path& path)
{
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const bool header = std::find(headerExtensions.begin(), headerExtensions.end(), extension) != headerExtensions.end();
    const bool source = std::find(sourceExtensions.begin(), sourceExtensions.end(), extension) != sourceExtensions.end();
    if (!header && !source)
        return {};
    std::error_code ec;
    for (const std::string& other : header ? sourceExtensions : headerExtensions) {
        fs::path candidate = path;
        candidate.replace_extension(other);
        if (fs::is_regular_file(candidate, ec))
            return candidate;
    }
    return {};
}

/** [path] is inside [root], after resolving links and ".." */
bool inside(const fs::path& path, const fs::path& root)
{
    if (root.empty())
        return false;
    std::error_code ec;
    const fs::path p = fs::weakly_canonical(path, ec);
    if (ec)
        return false;
    const fs::path r = fs::weakly_canonical(root, ec);
    if (ec)
        return false;
    auto pi = p.begin();
    for (auto ri = r.begin(); ri != r.end(); ++ri, ++pi)
        if (pi == p.end() || *pi != *ri)
            return false;
    return pi != p.end();
}

} // namespace

Refactoring::Refactoring(tmui::App& app, Rml::ElementDocument* document, EditorArea& editors, LanguageServers& servers,
                         Settings& settings)
    : app_(app), document_(document), editors_(editors), servers_(servers), settings_(settings)
{
    // Where the context actions menu opens: over the caret's line
    Rml::ElementPtr anchor = document_->CreateElement("div");
    anchor->SetClassNames("cm-caret-anchor");
    anchor_ = document_->AppendChild(std::move(anchor));
}

Refactoring::~Refactoring() { alive_.reset(); }

void Refactoring::message(const std::string& text) const
{
    if (onMessage)
        onMessage(text);
}

std::function<void()> Refactoring::track()
{
    ++pending_;
    const std::weak_ptr<char> alive = alive_;
    auto done = std::make_shared<bool>(false);
    return [this, alive, done] {
        if (!alive.expired() && !*done) {
            *done = true;
            --pending_;
        }
    };
}

Json Refactoring::positionParams(EditorTab& tab, std::size_t offset, bool utf8) const
{
    const LspPosition position = toLspPosition(tab.editor->buffer(), offset, utf8);
    return {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
            {"position", {{"line", position.line}, {"character", position.character}}}};
}

// --- Applying edits ---

Refactoring::Applied Refactoring::applyWorkspaceEdit(const Json& edit, bool utf8)
{
    Applied applied;
    const WorkspaceEditPlan plan = parseWorkspaceEdit(edit);
    if (!plan.unsupported.empty()) {
        applied.error = "CodeMan can't " + plan.unsupported.front() + " yet";
        return applied;
    }
    // Check everything first, so a refused edit changes nothing
    struct Closed {
        fs::path path;
        TextFile file;
        std::vector<TextEdit> edits;
    };
    std::vector<std::pair<EditorTab*, std::vector<TextEdit>>> open;
    std::vector<Closed> closed;
    for (const FileEdits& file : plan.files) {
        if (file.edits.empty())
            continue;
        if (EditorTab* tab = editors_.find(file.path)) {
            if (tab->editor->readOnly()) {
                applied.error = file.path.filename().string() + " is read-only";
                return applied;
            }
            open.push_back({tab, toTextEdits(tab->editor->buffer(), file.edits, utf8)});
            continue;
        }
        if (!inside(file.path, projectRoot ? projectRoot() : fs::path())) {
            applied.error = file.path.filename().string() + " is outside the project; open it to change it";
            return applied;
        }
        TextFile text = readTextFile(file.path);
        if (!text.ok || text.binary) {
            applied.error = "couldn't read " + file.path.filename().string() + (text.error.empty() ? "" : ": " + text.error);
            return applied;
        }
        std::vector<TextEdit> edits = toTextEdits(TextBuffer(text.text), file.edits, utf8);
        closed.push_back({file.path, std::move(text), std::move(edits)});
    }
    for (auto& [tab, edits] : open) {
        applied.edits += edits.size();
        ++applied.files;
        tab->editor->run([&](EditModel& m) {
            m.breakUndoGroup();
            m.apply(std::move(edits));
            m.breakUndoGroup();
        });
    }
    std::vector<std::string> failed;
    for (Closed& c : closed) {
        std::string error;
        const std::string text = applyTextEdits(c.file.text, c.edits);
        if (!writeTextFile(c.path, text, c.file.bom, c.file.encoding, &error)) {
            failed.push_back(c.path.filename().string() + " (" + error + ")");
            continue;
        }
        applied.edits += c.edits.size();
        ++applied.files;
    }
    applied.ok = failed.empty();
    if (!failed.empty())
        applied.error = "couldn't write " + failed.front();
    return applied;
}

// --- Rename ---

void Refactoring::rename()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    LspClient* client = servers_.clientFor(*tab);
    if (!client || !client->supports("renameProvider")) {
        message("No language server can rename in " + tab->language + " files");
        return;
    }
    const std::size_t offset = tab->editor->caret();
    const fs::path path = tab->path;
    const std::string word = wordAt(tab->editor->buffer(), offset);
    const std::weak_ptr<char> alive = alive_;
    auto ask = [this, alive, path, offset](const std::string& name) {
        if (alive.expired())
            return;
        EditorTab* tab = editors_.find(path);
        if (!tab || name.empty()) {
            message("There's nothing to rename here");
            return;
        }
        tmui::editText(app_.context(), {.label = "Rename", .value = name, .hint = "New name for " + name},
                       [this, alive, path, offset, name](const std::string& newName) {
                           if (alive.expired())
                               return true;
                           if (!isIdentifier(newName))
                               return false;
                           EditorTab* tab = editors_.find(path);
                           if (tab && newName != name)
                               renameTo(*tab, offset, newName);
                           if (tab)
                               tab->editor->focusEditor();
                           return true;
                       });
    };
    const Json provider = client->capabilities().value("renameProvider", Json());
    if (!(provider.is_object() && provider.value("prepareProvider", false))) {
        ask(word);
        return;
    }
    // Ask the server what it would rename, and what it's called
    const bool utf8 = client->utf8();
    auto done = track();
    client->request(
        "textDocument/prepareRename", positionParams(*tab, offset, utf8),
        [this, alive, path, word, utf8, ask, done](const Json& result) {
            const std::optional<PrepareRename> prepared = parsePrepareRename(result);
            app_.post([this, alive, path, word, utf8, ask, done, prepared] {
                done();
                if (alive.expired())
                    return;
                if (!prepared) {
                    message("This can't be renamed");
                    return;
                }
                std::string name = prepared->placeholder;
                if (name.empty() && prepared->range)
                    if (EditorTab* tab = editors_.find(path)) {
                        const TextBuffer& buffer = tab->editor->buffer();
                        const std::size_t a = fromLspPosition(buffer, prepared->range->start, utf8);
                        const std::size_t b = fromLspPosition(buffer, prepared->range->end, utf8);
                        if (b > a)
                            name = buffer.text(a, b - a);
                    }
                ask(name.empty() ? word : name);
            });
        },
        [this, alive, done](const Json& error) {
            const std::string text = error.value("message", "the server couldn't say why");
            app_.post([this, alive, done, text] {
                done();
                if (!alive.expired())
                    message("Can't rename this: " + text);
            });
        });
}

void Refactoring::renameTo(EditorTab& tab, std::size_t offset, const std::string& newName)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("renameProvider"))
        return;
    const bool utf8 = client->utf8();
    Json params = positionParams(tab, offset, utf8);
    params["newName"] = newName;
    const std::string oldName = wordAt(tab.editor->buffer(), offset);
    const std::weak_ptr<char> alive = alive_;
    auto done = track();
    client->request(
        "textDocument/rename", std::move(params),
        [this, alive, utf8, oldName, newName, done](const Json& result) {
            app_.post([this, alive, utf8, oldName, newName, done, result] {
                done();
                if (alive.expired())
                    return;
                const Applied applied = applyWorkspaceEdit(result, utf8);
                if (!applied.ok && !applied.error.empty())
                    message("Couldn't rename: " + applied.error);
                else if (applied.edits == 0)
                    message("Nothing to rename");
                else
                    message("Renamed " + oldName + " to " + newName + ": " + plural(applied.edits, "place", "places") +
                            " in " + plural(applied.files, "file", "files"));
            });
        },
        [this, alive, done](const Json& error) {
            const std::string text = error.value("message", "the server couldn't say why");
            app_.post([this, alive, done, text] {
                done();
                if (!alive.expired())
                    message("Couldn't rename: " + text);
            });
        });
}

// --- Find Usages ---

void Refactoring::findUsages()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    LspClient* client = servers_.clientFor(*tab);
    if (!client || !client->supports("referencesProvider")) {
        message("No language server finds usages in " + tab->language + " files");
        return;
    }
    const bool utf8 = client->utf8();
    Json params = positionParams(*tab, tab->editor->caret(), utf8);
    params["context"] = {{"includeDeclaration", true}};
    const std::string name = wordAt(tab->editor->buffer(), tab->editor->caret());
    const std::weak_ptr<char> alive = alive_;
    auto done = track();
    client->request(
        "textDocument/references", std::move(params),
        [this, alive, utf8, name, done](const Json& result) {
            // Group by file, in the server's order within each
            std::map<fs::path, std::vector<LspRange>> byFile;
            if (result.is_array())
                for (const Json& location : result)
                    if (location.is_object() && location.contains("uri") && location["uri"].is_string()) {
                        const std::string path = LspClient::uriPath(location["uri"].get<std::string>());
                        if (!path.empty())
                            byFile[fs::path(path)].push_back(parseRange(location.value("range", Json())));
                    }
            app_.post([this, alive, utf8, name, done, byFile = std::move(byFile)] {
                done();
                if (alive.expired())
                    return;
                std::vector<FileMatches> files;
                std::size_t count = 0;
                for (const auto& [path, ranges] : byFile) {
                    TextBuffer read;
                    const TextBuffer* buffer = nullptr;
                    if (EditorTab* open = editors_.find(path)) {
                        buffer = &open->editor->buffer();
                    } else {
                        TextFile file = readTextFile(path);
                        if (!file.ok || file.binary)
                            continue;
                        read = TextBuffer(std::move(file.text));
                        buffer = &read;
                    }
                    FileMatches matches{path, {}};
                    for (const LspRange& range : ranges) {
                        LineMatch m;
                        m.offset = fromLspPosition(*buffer, range.start, utf8);
                        m.length = std::max(m.offset, fromLspPosition(*buffer, range.end, utf8)) - m.offset;
                        m.line = buffer->lineOf(m.offset);
                        m.column = m.offset - buffer->lineStart(m.line);
                        m.lineText = buffer->lineText(m.line);
                        while (!m.lineText.empty() && (m.lineText.back() == '\r' || m.lineText.back() == '\n'))
                            m.lineText.pop_back();
                        matches.matches.push_back(std::move(m));
                    }
                    std::sort(matches.matches.begin(), matches.matches.end(),
                              [](const LineMatch& a, const LineMatch& b) { return a.offset < b.offset; });
                    count += matches.matches.size();
                    files.push_back(std::move(matches));
                }
                if (count == 0) {
                    message("No usages of " + name + " found");
                    return;
                }
                if (onUsages)
                    onUsages("Usages of " + name + ": " + plural(count, "usage", "usages") + " in " +
                                 plural(files.size(), "file", "files"),
                             std::move(files));
            });
        },
        [this, alive, done](const Json& error) {
            const std::string text = error.value("message", "the server couldn't say why");
            app_.post([this, alive, done, text] {
                done();
                if (!alive.expired())
                    message("Couldn't find usages: " + text);
            });
        });
}

// --- Reformat ---

void Refactoring::reformat()
{
    EditorTab* tab = editors_.active();
    if (!tab || tab->editor->readOnly())
        return;
    LspClient* client = servers_.clientFor(*tab);
    const EditModel& model = tab->editor->model();
    const bool range = model.hasSelection() && model.selections().size() == 1;
    const char* provider = range ? "documentRangeFormattingProvider" : "documentFormattingProvider";
    if (!client || !client->supports(provider)) {
        // Without a formatter, the indents query still fixes the indentation
        bool indented = false;
        tab->editor->run([&](EditModel& m) { indented = m.autoIndentLines(!range); });
        message(indented ? std::string(range ? "Indented the selected lines" : "Indented the file") +
                               " (no language server formats " + tab->language + " files)"
                         : "No language server formats " + tab->language + " files");
        return;
    }
    const bool utf8 = client->utf8();
    const TextBuffer& buffer = tab->editor->buffer();
    Json params = {{"textDocument", {{"uri", LanguageServers::uriOf(*tab)}}},
                   {"options",
                    {{"tabSize", settings_.get("editor.tabSize", 4)},
                     {"insertSpaces", model.insertSpaces},
                     {"trimTrailingWhitespace", true},
                     {"insertFinalNewline", true}}}};
    if (range) {
        const Selection& s = model.primary();
        params["range"] = rangeJson(toLspPosition(buffer, s.from(), utf8), toLspPosition(buffer, s.to(), utf8));
    }
    const fs::path path = tab->path;
    const std::uint64_t version = buffer.version();
    const std::weak_ptr<char> alive = alive_;
    auto done = track();
    client->request(
        range ? "textDocument/rangeFormatting" : "textDocument/formatting", std::move(params),
        [this, alive, path, version, utf8, range, done](const Json& result) {
            std::vector<LspTextEdit> edits = parseTextEdits(result);
            app_.post([this, alive, path, version, utf8, range, done, edits = std::move(edits)] {
                done();
                if (alive.expired())
                    return;
                EditorTab* tab = editors_.find(path);
                if (!tab)
                    return;
                if (tab->editor->buffer().version() != version) {
                    message("The file changed while it was being formatted; try again");
                    return;
                }
                std::vector<TextEdit> bytes = toTextEdits(tab->editor->buffer(), edits, utf8);
                if (bytes.empty()) {
                    message(range ? "The selection is already formatted" : "The file is already formatted");
                    return;
                }
                tab->editor->run([&](EditModel& m) {
                    m.breakUndoGroup();
                    m.apply(std::move(bytes));
                    m.breakUndoGroup();
                });
                message(range ? "Reformatted the selection" : "Reformatted the file");
            });
        },
        [this, alive, done](const Json& error) {
            const std::string text = error.value("message", "the server couldn't say why");
            app_.post([this, alive, done, text] {
                done();
                if (!alive.expired())
                    message("Couldn't reformat: " + text);
            });
        });
}

// --- Context actions ---

void Refactoring::showActions()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    const fs::path path = tab->path;
    requestActions(*tab, [this, path](std::vector<CodeAction> actions) {
        EditorTab* tab = editors_.find(path);
        if (!tab || tab != editors_.active())
            return;
        if (actions.empty()) {
            message("No actions here");
            return;
        }
        actionsMenu(*tab, std::move(actions));
    });
}

void Refactoring::requestActions(EditorTab& tab, std::function<void(std::vector<CodeAction>)> done)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !client->supports("codeActionProvider")) {
        message("No language server has actions for " + tab.language + " files");
        return;
    }
    const bool utf8 = client->utf8();
    const TextBuffer& buffer = tab.editor->buffer();
    const Selection& s = tab.editor->model().primary();
    const LspPosition from = toLspPosition(buffer, s.from(), utf8);
    const LspPosition to = toLspPosition(buffer, s.to(), utf8);
    // The problems on the lines the selection touches, so the server can offer their fixes
    Json diagnostics = Json::array();
    const auto& all = servers_.diagnostics();
    if (const auto it = all.find(tab.path); it != all.end())
        for (const Diagnostic& d : it->second)
            if (d.start.line <= to.line && d.end.line >= from.line)
                diagnostics.push_back(diagnosticJson(d));
    Json params = {{"textDocument", {{"uri", LanguageServers::uriOf(tab)}}},
                   {"range", rangeJson(from, to)},
                   {"context", {{"diagnostics", diagnostics}, {"triggerKind", 1}}}};
    const std::weak_ptr<char> alive = alive_;
    auto tracked = track();
    client->request(
        "textDocument/codeAction", std::move(params),
        [this, alive, done, tracked](const Json& result) {
            std::vector<CodeAction> actions = parseCodeActions(result);
            app_.post([alive, done, tracked, actions = std::move(actions)]() mutable {
                tracked();
                if (!alive.expired())
                    done(std::move(actions));
            });
        },
        [this, alive, tracked](const Json& error) {
            const std::string text = error.value("message", "the server couldn't say why");
            app_.post([this, alive, tracked, text] {
                tracked();
                if (!alive.expired())
                    message("Couldn't get actions: " + text);
            });
        });
}

void Refactoring::actionsMenu(EditorTab& tab, std::vector<CodeAction> actions)
{
    EditorElement* editor = tab.editor;
    const Rml::Vector2f at = editor->pointOf(editor->caret());
    anchor_->SetProperty("left", px(at.x));
    anchor_->SetProperty("top", px(at.y));
    anchor_->SetProperty("height", px(editor->lineHeight()));
    document_->UpdateDocument();
    std::vector<tmui::MenuItem> items;
    const fs::path path = tab.path;
    for (CodeAction& action : actions) {
        tmui::MenuItem item;
        item.text = action.title;
        item.icon = action.kind.rfind("quickfix", 0) == 0 ? "codeman://icons/problems.svg" : "";
        if (!action.disabled.empty()) {
            item.enabled = false;
            item.trailingText = action.disabled;
        }
        item.onClick = [this, path, action = std::move(action)] {
            if (EditorTab* tab = editors_.find(path))
                runAction(*tab, action);
        };
        items.push_back(std::move(item));
    }
    tmui::openMenu(anchor_, std::move(items),
                   {.offsetY = 2.f, .minWidth = 280.f, .onClose = [this, path] {
                        if (EditorTab* tab = editors_.find(path))
                            tab->editor->focusEditor();
                    }});
}

void Refactoring::runAction(EditorTab& tab, const CodeAction& action)
{
    LspClient* client = servers_.clientFor(tab);
    if (!client || !action.disabled.empty())
        return;
    const bool utf8 = client->utf8();
    const std::weak_ptr<char> alive = alive_;
    const fs::path path = tab.path;
    // An action that comes without its edit or command is resolved first
    if (action.edit.is_null() && action.command.is_null()) {
        const Json provider = client->capabilities().value("codeActionProvider", Json());
        if (provider.is_object() && provider.value("resolveProvider", false)) {
            auto done = track();
            client->request("codeAction/resolve", action.raw, [this, alive, path, done](const Json& result) {
                std::vector<CodeAction> resolved = parseCodeActions(Json::array({result}));
                app_.post([this, alive, path, done, resolved = std::move(resolved)] {
                    done();
                    if (alive.expired() || resolved.empty())
                        return;
                    if (EditorTab* tab = editors_.find(path); tab && (!resolved[0].edit.is_null() || !resolved[0].command.is_null()))
                        runAction(*tab, resolved[0]);
                });
            });
        }
        return;
    }
    if (!action.edit.is_null()) {
        const Applied applied = applyWorkspaceEdit(action.edit, utf8);
        if (!applied.ok) {
            message("Couldn't apply \"" + action.title + "\": " + applied.error);
            return;
        }
    }
    if (action.command.is_object() && action.command.contains("command")) {
        // The server runs it, and usually sends its edit back with workspace/applyEdit
        Json params = {{"command", action.command["command"]}};
        if (action.command.contains("arguments"))
            params["arguments"] = action.command["arguments"];
        auto done = track();
        const std::string title = action.title;
        client->request(
            "workspace/executeCommand", std::move(params),
            [this, alive, done](const Json&) { app_.post([alive, done] { if (!alive.expired()) done(); }); },
            [this, alive, done, title](const Json& error) {
                const std::string text = error.value("message", "the server couldn't say why");
                app_.post([this, alive, done, title, text] {
                    done();
                    if (!alive.expired())
                        message("Couldn't run \"" + title + "\": " + text);
                });
            });
    }
}

// --- Header and source ---

void Refactoring::switchHeaderSource()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    const fs::path path = tab->path;
    const std::weak_ptr<char> alive = alive_;
    auto fallback = [this, path] {
        const fs::path other = counterpart(path);
        if (other.empty())
            message("No header or source beside " + path.filename().string());
        else if (onOpen)
            onOpen(other);
    };
    LspClient* client = servers_.clientFor(*tab);
    // clangd's extension; other servers just answer an error
    if (!client || client->capabilities().is_null()) {
        fallback();
        return;
    }
    auto done = track();
    client->request(
        "textDocument/switchSourceHeader", {{"uri", LanguageServers::uriOf(*tab)}},
        [this, alive, fallback, done](const Json& result) {
            const std::string other = result.is_string() ? LspClient::uriPath(result.get<std::string>()) : std::string();
            app_.post([this, alive, fallback, done, other] {
                done();
                if (alive.expired())
                    return;
                if (other.empty())
                    fallback();
                else if (onOpen)
                    onOpen(fs::path(other));
            });
        },
        [this, alive, fallback, done](const Json&) {
            app_.post([alive, fallback, done] {
                done();
                if (!alive.expired())
                    fallback();
            });
        });
}

} // namespace cm
