#include "LanguageServers.hpp"

#include "EditorArea.hpp"
#include "core/Settings.hpp"
#include "ext/Packs.hpp"
#include "ext/ServerInstall.hpp"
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
    for (auto& [id, install] : installs_) {
        *install.cancel = true;
        install.thread.join();
    }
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
    server.generation = ++generations_;
    server.launchSettings = settings_.userValue("lsp." + def.id + ".path").dump() + settings_.userValue("lsp." + def.id + ".java").dump() +
                            settings_.userValue("lsp." + def.id + ".args").dump() + settings_.userValue("lsp." + def.id + ".bundles").dump();
    server.bundles = 0;
    server.withoutJdk = false;
    // One that imports the build itself waits for trust
    if (def.requiresTrust && !trusted_) {
        server.state = State::Stopped;
        server.detail = def.name + " starts once the project is trusted: it runs the project's build to read it";
        status();
        return;
    }
    // The program and its arguments come from the user's settings only, not the project's (see Settings::userValue)
    const std::string program = findServerProgram(def, settings_.getFromUser("lsp." + def.id + ".path", std::string()));
    if (program.empty()) {
        server.state = installs_.count(def.id) ? State::Downloading : State::Missing;
        server.detail = def.install.empty() ? def.name + " wasn't found" : def.install;
        // tools.download: "automatic" gets it now, "ask" offers it, "never" only says what's missing. The user's own
        // setting: a project can't make CodeMan download
        const std::string mode = settings_.getFromUser("tools.download", std::string("automatic"));
        const std::string offer = mode == "never" ? std::string() : downloadable(def.id);
        if (server.state == State::Missing && !offer.empty() && mode != "ask" && !downloadFailed_.count(def.id)) {
            if (onMessage)
                onMessage("Downloading " + offer + " for " + def.name + "'s features. (tools.download in your "
                          "settings: \"ask\" to be asked first)");
            download(def.id);
            return;
        }
        if (onMessage && server.state == State::Missing)
            onMessage(def.name + " wasn't found, so " + def.name + "'s features are off. " +
                      (offer.empty() ? def.install
                                     : "Click " + def.name + " in the status bar to download " + offer +
                                           ", or install it yourself. " + def.install));
        status();
        return;
    }
    // "{name}" in the command and settings: the pack's vars, the program, the server's data folder, and its java
    std::map<std::string, std::string> vars = def.vars;
    if (!trusted_)
        for (const auto& [name, value] : def.untrustedVars)
            vars[name] = value;
    vars["program"] = program;
    vars["root"] = root_.string();
    vars["jdk"] = jdkHome ? jdkHome() : std::string();
    // One that reads the project's JDK (kotlin-lsp's JAVA_HOME) starts without it, but asks for one
    server.withoutJdk = vars["jdk"].empty() &&
                        std::any_of(def.environment.begin(), def.environment.end(), [](const auto& variable) {
                            return variable.second.find("{jdk}") != std::string::npos;
                        });
    if (server.withoutJdk && onNeedJava)
        onNeedJava(0);
    if (!stateFolder_.empty()) {
        const fs::path data = stateFolder_ / ("lsp-" + def.id);
        std::error_code ec;
        fs::create_directories(data, ec);
        vars["data"] = data.string();
    }
    if (def.java > 0) {
        const std::string chosen = settings_.getFromUser("lsp." + def.id + ".java", std::string());
        const std::string java = !chosen.empty() ? chosen : javaFor ? javaFor(def.java) : std::string();
        if (java.empty()) {
            server.state = State::Missing;
            server.detail = def.name + " needs Java " + std::to_string(def.java) + " or newer to run";
            if (onMessage)
                onMessage(server.detail + ", and no JDK that new was found. Project JDK… downloads one, or set lsp." +
                          def.id + ".java to a java.");
            status();
            if (onNeedJava)
                onNeedJava(def.java);
            return;
        }
        vars["java"] = java;
    }
    auto substitute = [&](std::string text) {
        for (const auto& [name, value] : vars) {
            const std::string key = "{" + name + "}";
            for (std::size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
                text.replace(at, key.size(), value);
        }
        // "{program}/../../config": a folder beside the program's
        if (text.find("/../") != std::string::npos && text.find('=') == std::string::npos)
            text = fs::path(text).lexically_normal().string();
        else if (const std::size_t eq = text.find('='); eq != std::string::npos && text.find("/../", eq) != std::string::npos)
            text = text.substr(0, eq + 1) + fs::path(text.substr(eq + 1)).lexically_normal().string();
        return text;
    };
    std::vector<std::string> command;
    for (const std::string& arg : def.command)
        command.push_back(substitute(arg));
    command[0] = def.java > 0 ? vars["java"] : program;
    if (!trusted_)
        for (std::size_t i = 0; i < def.untrustedArgs.size(); ++i)
            command.insert(command.begin() + std::ptrdiff_t(1 + i), substitute(def.untrustedArgs[i]));
    if (!def.compileCommandsArgument.empty() && !compileCommandsDir_.empty()) {
        std::string arg = def.compileCommandsArgument;
        if (const std::size_t at = arg.find("{dir}"); at != std::string::npos)
            arg.replace(at, 5, compileCommandsDir_.string());
        command.push_back(arg);
    }
    for (const std::string& arg : settings_.getFromUser("lsp." + def.id + ".args", std::vector<std::string>()))
        command.push_back(arg);

    server.command = command;
    LspClient::Options options;
    options.command = command;
    options.rootPath = root_.string();
    // Settings: the pack's, with its untrusted ones over them until the project is trusted, and "{...}" filled in
    std::function<void(nlohmann::json&)> resolve = [&](nlohmann::json& value) {
        if (value.is_string()) {
            const std::string text = value.get<std::string>();
            if (text.size() > 2 && text.front() == '{' && text.back() == '}' && values.count(text.substr(1, text.size() - 2)))
                value = values.at(text.substr(1, text.size() - 2))();
            else if (text.find('{') != std::string::npos)
                value = substitute(text);
        } else if (value.is_object() || value.is_array()) {
            for (auto& item : value)
                resolve(item);
        }
    };
    nlohmann::json settings = def.settings;
    nlohmann::json initialization = def.initializationOptions;
    if (!trusted_ && !def.untrustedSettings.is_null())
        settings.merge_patch(def.untrustedSettings);
    // A server that takes its settings at start (JDT LS) gets the same ones
    if (initialization.is_object() && initialization.contains("settings"))
        initialization["settings"] = settings;
    // Its plugins: the pack's that are installed, and the user's own (lsp.<id>.bundles); none while untrusted, as the
    // syntax server has no use for them
    if (!def.bundles.empty() && trusted_ && initialization.is_object()) {
        nlohmann::json bundles = nlohmann::json::array();
        for (const std::string& bundle : def.bundles)
            if (const DebugAdapterDef* adapter = packRegistry().debugAdapter(bundle))
                if (const std::string jar = installedProgram(adapter->id, adapter->download); !jar.empty())
                    bundles.push_back(jar);
        for (const std::string& jar : settings_.getFromUser("lsp." + def.id + ".bundles", std::vector<std::string>()))
            bundles.push_back(jar);
        initialization["bundles"] = bundles;
        server.bundles = bundles.size();
    }
    resolve(settings);
    resolve(initialization);
    options.initializationOptions = initialization;
    options.settings = settings;
    for (const auto& [name, value] : def.environment)
        if (const std::string v = substitute(value); !v.empty())
            options.environment.emplace_back(name, v);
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
    server.client->onDiagnosticsRefresh([later] {
        later([](Server& s) {
            if (s.client && s.client->pullsDiagnostics())
                for (auto& [tab, document] : s.documents)
                    s.client->pullDiagnostics(document.uri);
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
    if (server.client->pullsDiagnostics())
        server.client->pullDiagnostics(it->second.uri);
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
        if (server->client->pullsDiagnostics())
            server->client->pullDiagnostics(it->second.uri);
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
            // A server that doesn't publish is asked: once the last ask is answered
            if (server->client->pullsDiagnostics())
                server->client->pullDiagnostics(document.uri);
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

void LanguageServers::restartMissing()
{
    std::vector<std::string> missing;
    for (const auto& [id, server] : servers_)
        if (server->state == State::Missing || server->withoutJdk)
            missing.push_back(id);
    for (const std::string& id : missing)
        restart(id);
}

void LanguageServers::settingsChanged()
{
    std::vector<std::string> again;
    for (const auto& [id, server] : servers_) {
        const std::string now = settings_.userValue("lsp." + id + ".path").dump() + settings_.userValue("lsp." + id + ".java").dump() +
                                settings_.userValue("lsp." + id + ".args").dump() + settings_.userValue("lsp." + id + ".bundles").dump();
        if (now != server->launchSettings && server->state != State::Downloading)
            again.push_back(id);
    }
    for (const std::string& id : again)
        restart(id);
}

void LanguageServers::setTrusted(bool trusted)
{
    if (trusted == trusted_)
        return;
    trusted_ = trusted;
    std::vector<std::string> again;
    for (const auto& [id, server] : servers_) {
        const LanguageServerDef& def = *server->def;
        const bool differs = !def.untrustedSettings.is_null() || !def.untrustedVars.empty() || !def.untrustedArgs.empty();
        if (differs && (server->state == State::Starting || server->state == State::Ready))
            again.push_back(id);
        // One that waited for trust starts now; one that runs stops when trust is taken away
        else if (def.requiresTrust && (trusted ? server->state == State::Stopped : server->state != State::Stopped))
            again.push_back(id);
    }
    for (const std::string& id : again)
        restart(id);
}

void LanguageServers::setCompileCommandsDir(const fs::path& dir)
{
    if (dir == compileCommandsDir_)
        return;
    compileCommandsDir_ = dir;
    // Running servers that take it start again with it; the rest pick it up when they start
    std::vector<std::string> again;
    for (const auto& [id, server] : servers_)
        if (!server->def->compileCommandsArgument.empty() &&
            (server->state == State::Starting || server->state == State::Ready))
            again.push_back(id);
    for (const std::string& id : again)
        restart(id);
}

std::string LanguageServers::downloadable(const std::string& id) const
{
    const LanguageServerDef* def = packRegistry().server(id);
    if (!def || !def->download || serverInstallRoot().empty())
        return {};
    std::string text = def->name + " " + def->download->version;
    if (def->download->size > 0)
        text += " (" + std::to_string((def->download->size + 500'000) / 1'000'000) + " MB)";
    return text;
}

void LanguageServers::download(const std::string& id)
{
    const LanguageServerDef* def = packRegistry().server(id);
    if (!def || !def->download || installs_.count(id))
        return;
    Install& install = installs_[id];
    install.progress = "Downloading";
    if (auto it = servers_.find(id); it != servers_.end() && it->second->state == State::Missing)
        it->second->state = State::Downloading;
    status();
    // The worker posts its progress and its end; the definition outlives it (the registry keeps it)
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive](std::function<void()> work) {
        app_.post([alive, work = std::move(work)] {
            if (!alive.expired())
                work();
        });
    };
    install.thread = std::thread([this, def, id, post, cancel = install.cancel] {
        int shown = -1;
        InstallResult result = installServer(
            *def,
            [&](const InstallProgress& p) {
                const int percent = p.extracting ? 101 : p.total ? int(std::min<std::uint64_t>(100, p.bytes * 100 / p.total)) : 0;
                if (percent == shown)
                    return;
                shown = percent;
                post([this, id, percent] {
                    if (auto it = installs_.find(id); it != installs_.end()) {
                        it->second.progress = percent > 100 ? "Unpacking" : "Downloading " + std::to_string(percent) + "%";
                        status();
                    }
                });
            },
            *cancel);
        // Then its plugins, if they aren't there yet; one that fails leaves the server working without it
        if (result.ok)
            for (const std::string& bundle : def->bundles) {
                const DebugAdapterDef* adapter = packRegistry().debugAdapter(bundle);
                if (!adapter || !adapter->download || !installedProgram(adapter->id, adapter->download).empty())
                    continue;
                post([this, id, name = adapter->name] {
                    if (auto it = installs_.find(id); it != installs_.end()) {
                        it->second.progress = "Downloading " + name;
                        status();
                    }
                });
                const InstallResult plugin = installDownload(adapter->name, adapter->id, adapter->download, [](const InstallProgress&) {}, *cancel);
                if (!plugin.ok && !*cancel)
                    result.error = "its plugin " + adapter->name + " couldn't be downloaded: " + plugin.error;
            }
        post([this, id, result] { finishInstall(id, result.ok, result.program, result.error); });
    });
}

void LanguageServers::cancelDownload(const std::string& id)
{
    if (auto it = installs_.find(id); it != installs_.end())
        *it->second.cancel = true;
}

void LanguageServers::finishInstall(const std::string& id, bool ok, const std::string& program, const std::string& error)
{
    auto it = installs_.find(id);
    if (it == installs_.end())
        return;
    it->second.thread.join(); // it's done: this was its last word
    const bool cancelled = *it->second.cancel;
    installs_.erase(it);
    if (!ok)
        downloadFailed_.insert(id);
    const LanguageServerDef* def = packRegistry().server(id);
    const std::string name = def ? def->name : id;
    if (onMessage) {
        if (ok)
            onMessage("Downloaded " + name + " to " + program);
        else if (!cancelled)
            onMessage("Couldn't download " + name + ": " + error);
    }
    auto server = servers_.find(id);
    if (server == servers_.end()) {
        status();
        return;
    }
    if (ok) {
        restart(id);
    } else {
        server->second->state = State::Missing;
        status();
    }
}

void LanguageServers::stop(const std::string& id)
{
    auto it = servers_.find(id);
    if (it == servers_.end())
        return;
    Server& server = *it->second;
    server.generation = ++generations_;
    server.client.reset();
    server.progress.clear();
    server.state = State::Stopped;
    clearDiagnostics(server);
    status();
}

void LanguageServers::forget(const std::string& id)
{
    auto it = servers_.find(id);
    if (it == servers_.end())
        return;
    stop(id);
    servers_.erase(it);
    status();
}

std::vector<std::string> LanguageServers::ids() const
{
    std::vector<std::string> out;
    for (const auto& [id, server] : servers_)
        out.push_back(id);
    return out;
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

void LanguageServers::filesChanged(const std::vector<std::pair<fs::path, LspClient::FileChange>>& changes)
{
    if (changes.empty())
        return;
    std::vector<std::pair<std::string, LspClient::FileChange>> list;
    for (const auto& [path, change] : changes)
        list.emplace_back(path.string(), change);
    for (auto& [id, server] : servers_)
        if (server->state == State::Ready && server->client)
            server->client->filesChanged(list);
}

bool LanguageServers::ensureFor(const std::string& languageId)
{
    const LanguageServerDef* def = packRegistry().serverFor(languageId);
    if (root_.empty() || !def || !settings_.get("lsp." + def->id + ".enabled", true))
        return false;
    if (!servers_.count(def->id)) {
        auto server = std::make_unique<Server>();
        server->def = def;
        start(*servers_.emplace(def->id, std::move(server)).first->second);
    }
    return true;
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
        s.command = server->command;
        if (auto install = installs_.find(id); install != installs_.end())
            s.progress = install->second.progress;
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
