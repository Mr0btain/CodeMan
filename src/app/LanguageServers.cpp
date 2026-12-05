#include "LanguageServers.hpp"

#include "EditorArea.hpp"
#include "core/Settings.hpp"
#include "ext/Packs.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"

#include <tmui/App.hpp>

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;

LanguageServers::LanguageServers(tmui::App& app, Settings& settings) : app_(app), settings_(settings) {}

LanguageServers::~LanguageServers()
{
    alive_.reset();
    for (auto& [id, server] : servers_)
        server->client.reset(); // shuts it down
}

std::string LanguageServers::uriOf(const EditorTab& tab) { return LspClient::fileUri(tab.path.string()); }

void LanguageServers::setRoot(const fs::path& root)
{
    for (auto& [id, server] : servers_) {
        server->client.reset();
        server->documents.clear();
    }
    servers_.clear();
    std::vector<fs::path> files;
    for (const auto& [file, list] : diagnostics_)
        files.push_back(file);
    diagnostics_.clear();
    diagnosticsServer_.clear();
    root_ = root;
    for (const fs::path& file : files)
        if (onDiagnostics)
            onDiagnostics(file);
    status();
}

LanguageServers::Server* LanguageServers::serverFor(const EditorTab& tab, bool create)
{
    if (root_.empty() || tab.largeFile)
        return nullptr;
    const LanguageDef* language = packRegistry().forFile(tab.path);
    const LanguageServerDef* def = language ? packRegistry().serverFor(language->id) : nullptr;
    if (!def || !settings_.get("lsp." + def->id + ".enabled", true))
        return nullptr;
    auto it = servers_.find(def->id);
    if (it == servers_.end()) {
        if (!create)
            return nullptr;
        auto server = std::make_unique<Server>();
        server->def = def;
        it = servers_.emplace(def->id, std::move(server)).first;
        start(*it->second);
    }
    return it->second.get();
}

void LanguageServers::start(Server& server)
{
    const LanguageServerDef& def = *server.def;
    server.client.reset();
    server.progress.clear();
    ++server.generation;
    // The program and its arguments come from the user's settings only, not the project's (see Settings::userValue)
    const std::string program = findServerProgram(def, settings_.getFromUser("lsp." + def.id + ".path", std::string()));
    if (program.empty()) {
        server.state = State::Missing;
        server.detail = def.install.empty() ? def.name + " wasn't found" : def.install;
        if (onMessage)
            onMessage(def.name + " wasn't found, so " + def.name + "'s features are off. " + def.install);
        status();
        return;
    }
    std::vector<std::string> command = def.command;
    command[0] = program;
    for (const std::string& arg : settings_.getFromUser("lsp." + def.id + ".args", std::vector<std::string>()))
        command.push_back(arg);

    LspClient::Options options;
    options.command = command;
    options.rootPath = root_.string();
    options.initializationOptions = def.initializationOptions;
    options.settings = def.settings;
    server.client = LspClient::start(options);
    server.detail = program;
    if (!server.client) {
        server.state = State::Crashed;
        if (onMessage)
            onMessage("Couldn't start " + def.name + " (" + program + ")");
        status();
        return;
    }
    server.state = State::Starting;

    // The client's handlers run on its reader thread: they post to the UI thread, which checks the server is still
    // this run of it
    const std::string id = def.id;
    const int generation = server.generation;
    const std::weak_ptr<char> alive = alive_;
    auto later = [this, id, generation, alive](std::function<void(Server&)> work) {
        app_.post([this, id, generation, alive, work = std::move(work)] {
            if (alive.expired())
                return;
            auto it = servers_.find(id);
            if (it != servers_.end() && it->second->generation == generation)
                work(*it->second);
        });
    };
    server.client->onReady([this, later](const std::string&) {
        later([this](Server& s) {
            s.state = State::Ready;
            s.utf8 = s.client->utf8();
            for (auto& [tab, document] : s.documents)
                openDocument(s, *tab);
            status();
        });
    });
    server.client->onDiagnostics([this, later](const std::string& uri, std::vector<Diagnostic> list) {
        later([this, uri, list = std::move(list)](Server& s) mutable {
            const std::string path = LspClient::uriPath(uri);
            if (path.empty())
                return;
            const fs::path file = fs::path(path);
            if (list.empty()) {
                if (diagnostics_.erase(file) == 0)
                    return;
                diagnosticsServer_.erase(file);
            } else {
                diagnostics_[file] = std::move(list);
                diagnosticsServer_[file] = s.def->id;
            }
            if (onDiagnostics)
                onDiagnostics(file);
        });
    });
    server.client->onProgress([this, later](const LspProgress& progress) {
        later([this, progress](Server& s) {
            if (progress.done) {
                s.progress.erase(progress.token);
            } else {
                LspProgress& kept = s.progress[progress.token];
                kept.token = progress.token;
                if (!progress.title.empty())
                    kept.title = progress.title;
                kept.message = progress.message;
                if (progress.percentage >= 0)
                    kept.percentage = progress.percentage;
            }
            status();
        });
    });
    server.client->onApplyEdit([this, later](const nlohmann::json& edit, LspClient::ApplyReply reply) {
        later([this, edit, reply](Server& s) {
            if (onApplyEdit)
                onApplyEdit(edit, s.utf8, reply);
            else
                reply(false, "nothing in CodeMan applies edits");
        });
    });
    server.client->onExit([this, later](bool expected) {
        if (expected)
            return;
        later([this](Server& s) {
            ++s.crashes;
            clearDiagnostics(s);
            const std::string name = s.def->name;
            if (s.crashes <= 2) {
                if (onMessage)
                    onMessage(name + " stopped unexpectedly, so it was started again");
                start(s);
            } else {
                s.client.reset();
                s.state = State::Crashed;
                if (onMessage)
                    onMessage(name + " keeps stopping. Restart it from its status bar widget when it's fixed");
                status();
            }
        });
    });
    status();
}

void LanguageServers::openDocument(Server& server, EditorTab& tab)
{
    auto it = server.documents.find(&tab);
    if (it == server.documents.end() || !server.client || server.state != State::Ready)
        return;
    it->second.pending.clear();
    server.client->didOpen(it->second.uri, it->second.languageId, tab.editor->buffer().text());
}

void LanguageServers::opened(EditorTab& tab)
{
    Server* server = serverFor(tab, true);
    if (!server)
        return;
    const LanguageDef* language = packRegistry().forFile(tab.path);
    server->documents[&tab] = {uriOf(tab), language ? language->lspLanguageId(tab.path) : "plaintext", {}};
    openDocument(*server, tab);
    status();
}

void LanguageServers::closing(EditorTab& tab)
{
    for (auto& [id, server] : servers_) {
        auto it = server->documents.find(&tab);
        if (it == server->documents.end())
            continue;
        if (server->client && server->state == State::Ready)
            server->client->didClose(it->second.uri);
        server->documents.erase(it);
        status();
    }
    // A closed file's problems go with it
    const fs::path file = tab.path;
    if (diagnostics_.erase(file)) {
        diagnosticsServer_.erase(file);
        if (onDiagnostics)
            onDiagnostics(file);
    }
}

void LanguageServers::renamed(EditorTab& tab, const fs::path& from)
{
    // As a close under the old name and an open under the new one, which may be another language
    const fs::path now = tab.path;
    tab.path = from;
    closing(tab);
    tab.path = now;
    opened(tab);
}

void LanguageServers::changed(EditorTab& tab, const TextChange& change)
{
    for (auto& [id, server] : servers_) {
        auto it = server->documents.find(&tab);
        if (it == server->documents.end() || server->state != State::Ready)
            continue;
        // The text before the change's offset is as it was, so its position is the same before and after
        const LspPosition start = toLspPosition(tab.editor->buffer(), change.offset, server->utf8);
        it->second.pending.push_back({{start, positionAfter(start, change.removed, server->utf8)}, change.inserted});
    }
}

void LanguageServers::reset(EditorTab& tab)
{
    for (auto& [id, server] : servers_) {
        auto it = server->documents.find(&tab);
        if (it == server->documents.end() || server->state != State::Ready)
            continue;
        it->second.pending.clear();
        server->client->didChange(it->second.uri, tab.editor->buffer().text());
    }
}

void LanguageServers::flush()
{
    for (auto& [id, server] : servers_) {
        if (server->state != State::Ready || !server->client)
            continue;
        for (auto& [tab, document] : server->documents) {
            if (document.pending.empty())
                continue;
            const int kind = server->client->syncKind();
            if (kind == 2)
                server->client->didChange(document.uri, document.pending);
            else if (kind == 1)
                server->client->didChange(document.uri, tab->editor->buffer().text());
            document.pending.clear();
        }
    }
}

void LanguageServers::saved(EditorTab& tab)
{
    flush();
    for (auto& [id, server] : servers_) {
        auto it = server->documents.find(&tab);
        if (it != server->documents.end() && server->state == State::Ready)
            server->client->didSave(it->second.uri, tab.editor->buffer().text());
    }
}

void LanguageServers::clearDiagnostics(Server& server)
{
    std::vector<fs::path> files;
    for (const auto& [file, id] : diagnosticsServer_)
        if (id == server.def->id)
            files.push_back(file);
    for (const fs::path& file : files) {
        diagnostics_.erase(file);
        diagnosticsServer_.erase(file);
        if (onDiagnostics)
            onDiagnostics(file);
    }
}

void LanguageServers::restart(const std::string& id)
{
    auto it = servers_.find(id);
    if (it == servers_.end())
        return;
    Server& server = *it->second;
    clearDiagnostics(server);
    server.crashes = 0;
    start(server); // the documents open again once it's ready
}

void LanguageServers::stop(const std::string& id)
{
    auto it = servers_.find(id);
    if (it == servers_.end())
        return;
    Server& server = *it->second;
    ++server.generation;
    server.client.reset();
    server.progress.clear();
    server.state = State::Stopped;
    clearDiagnostics(server);
    status();
}

LspClient* LanguageServers::clientFor(const EditorTab& tab)
{
    Server* server = serverFor(tab, false);
    if (!server || server->state != State::Ready || !server->client || !server->documents.count(const_cast<EditorTab*>(&tab)))
        return nullptr;
    flush();
    return server->client.get();
}

std::string LanguageServers::serverIdFor(const EditorTab& tab)
{
    Server* server = serverFor(tab, false);
    return server ? server->def->id : std::string();
}

LspClient* LanguageServers::clientById(const std::string& id)
{
    const auto it = servers_.find(id);
    if (it == servers_.end() || it->second->state != State::Ready || !it->second->client)
        return nullptr;
    flush();
    return it->second->client.get();
}

bool LanguageServers::utf8(const fs::path& file) const
{
    const auto it = diagnosticsServer_.find(file);
    if (it == diagnosticsServer_.end())
        return true;
    const auto server = servers_.find(it->second);
    return server == servers_.end() || server->second->utf8;
}

std::vector<LanguageServers::Status> LanguageServers::statuses() const
{
    std::vector<Status> out;
    for (const auto& [id, server] : servers_) {
        Status s;
        s.id = id;
        s.name = server->def->name;
        s.state = server->state;
        s.detail = server->detail;
        s.openFiles = int(server->documents.size());
        // The first piece of work going, as "Indexing 40%"
        for (const auto& [token, progress] : server->progress) {
            s.progress = progress.title.empty() ? progress.message : progress.title;
            if (progress.percentage >= 0)
                s.progress += " " + std::to_string(progress.percentage) + "%";
            break;
        }
        out.push_back(std::move(s));
    }
    return out;
}

void LanguageServers::status()
{
    if (onStatus)
        onStatus();
}

} // namespace cm
