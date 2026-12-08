#include "LspClient.hpp"

#include "core/Process.hpp"

#include <cctype>
#include <cstdio>
#include <filesystem>

namespace cm {

namespace fs = std::filesystem;

namespace {

LspPosition position(const nlohmann::json& p)
{
    return {p.value("line", 0), p.value("character", 0)};
}

nlohmann::json json(LspPosition p) { return {{"line", p.line}, {"character", p.character}}; }

} // namespace

std::string LspClient::fileUri(const std::string& path)
{
    std::string generic = fs::absolute(fs::path(path)).lexically_normal().generic_string();
    std::string uri = "file://";
    if (!generic.empty() && generic[0] != '/')
        uri += '/'; // Windows: file:///C:/...
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char c : generic) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':')
            uri += char(c);
        else {
            uri += '%';
            uri += hex[c >> 4];
            uri += hex[c & 15];
        }
    }
    return uri;
}

std::string LspClient::uriPath(const std::string& uri)
{
    if (uri.rfind("file://", 0) != 0)
        return {};
    std::string path;
    for (std::size_t i = 7; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
            path += char(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            path += uri[i];
        }
    }
    // file:///C:/x on Windows: drop the slash before the drive
    if (path.size() > 2 && path[0] == '/' && path[2] == ':')
        path.erase(0, 1);
    return fs::path(path).lexically_normal().make_preferred().string();
}

std::unique_ptr<LspClient> LspClient::start(const Options& options)
{
    auto process = Process::start(options.command, ProcessOptions{.workingDir = options.rootPath, .environment = options.environment});
    if (!process)
        return nullptr;
    std::unique_ptr<LspClient> client(new LspClient());
    client->options_ = options;
    client->process_ = std::move(process);
    client->reader_ = std::thread([c = client.get()] { c->readLoop(); });

    const std::string root = fileUri(options.rootPath.empty() ? fs::current_path().string() : options.rootPath);
    Json params = {
        {"processId", nullptr},
        {"clientInfo", {{"name", "CodeMan"}, {"version", "0.0.1"}}},
        {"rootUri", root},
        {"workspaceFolders", Json::array({{{"uri", root}, {"name", fs::path(options.rootPath).filename().string()}}})},
        {"capabilities",
         {
             {"general", {{"positionEncodings", {"utf-8", "utf-16"}}}},
             {"textDocument",
              {
                  {"synchronization", {{"didSave", true}, {"dynamicRegistration", false}}},
                  {"publishDiagnostics", {{"relatedInformation", false}, {"codeDescriptionSupport", true}}},
                  {"diagnostic", {{"dynamicRegistration", false}, {"relatedDocumentSupport", false}}},
                  {"hover", {{"contentFormat", {"markdown", "plaintext"}}}},
                  {"definition", {{"linkSupport", true}}},
                  {"declaration", {{"linkSupport", true}}},
                  {"references", Json::object()},
                  {"semanticTokens",
                   {{"requests", {{"full", true}, {"range", false}}},
                    {"tokenTypes", {"namespace", "type", "class", "enum", "interface", "struct", "typeParameter",
                                    "parameter", "variable", "property", "enumMember", "event", "function", "method",
                                    "macro", "keyword", "modifier", "comment", "string", "number", "regexp",
                                    "operator", "decorator", "concept"}},
                    {"tokenModifiers", {"declaration", "definition", "readonly", "static", "deprecated", "abstract",
                                        "async", "modification", "documentation", "defaultLibrary"}},
                    {"formats", {"relative"}},
                    {"overlappingTokenSupport", false},
                    {"multilineTokenSupport", false}}},
                  {"inlayHint", Json::object()},
                  {"callHierarchy", Json::object()},
                  {"typeHierarchy", Json::object()},
                  {"rename", {{"prepareSupport", true}}},
                  {"formatting", Json::object()},
                  {"rangeFormatting", Json::object()},
                  {"codeAction",
                   {{"codeActionLiteralSupport",
                     {{"codeActionKind",
                       {{"valueSet", {"", "quickfix", "refactor", "refactor.extract", "refactor.inline", "refactor.rewrite",
                                      "source", "source.organizeImports"}}}}}},
                    {"isPreferredSupport", true},
                    {"dataSupport", true}}},
                  {"completion",
                   {{"completionItem",
                     {{"snippetSupport", true},
                      {"documentationFormat", {"markdown", "plaintext"}},
                      {"deprecatedSupport", true},
                      {"tagSupport", {{"valueSet", {1}}}},
                      {"resolveSupport", {{"properties", {"documentation", "detail", "additionalTextEdits"}}}}}},
                    {"contextSupport", true}}},
                  {"signatureHelp",
                   {{"signatureInformation",
                     {{"documentationFormat", {"markdown", "plaintext"}},
                      {"parameterInformation", {{"labelOffsetSupport", true}}},
                      {"activeParameterSupport", true}}},
                    {"contextSupport", true}}},
              }},
             {"window", {{"workDoneProgress", true}}},
             {"workspace",
              {{"configuration", true},
               {"workspaceFolders", true},
               {"applyEdit", true},
               {"workspaceEdit", {{"documentChanges", true}}},
               {"executeCommand", Json::object()},
               {"didChangeWatchedFiles", {{"dynamicRegistration", true}, {"relativePatternSupport", true}}},
               {"diagnostics", {{"refreshSupport", true}}}}},
         }},
    };
    if (!options.initializationOptions.is_null())
        params["initializationOptions"] = options.initializationOptions;
    LspClient* self = client.get();
    client->request("initialize", std::move(params), [self](const Json& result) {
        std::string encoding = "utf-16";
        const Json capabilities = result.value("capabilities", Json::object());
        if (capabilities.contains("positionEncoding") && capabilities["positionEncoding"].is_string())
            encoding = capabilities["positionEncoding"].get<std::string>();
        // clangd before the 3.17 field: its own extension
        else if (result.contains("offsetEncoding") && result["offsetEncoding"].is_string())
            encoding = result["offsetEncoding"].get<std::string>();
        int sync = 1;
        if (capabilities.contains("textDocumentSync")) {
            const Json& s = capabilities["textDocumentSync"];
            if (s.is_number_integer())
                sync = s.get<int>();
            else if (s.is_object())
                sync = s.value("change", 1);
        }
        {
            std::lock_guard lock(self->handlersMutex_);
            self->capabilities_ = capabilities;
            self->syncKind_ = sync;
            self->utf8_ = encoding == "utf-8";
        }
        self->notify("initialized", Json::object());
        self->ready_ = true;
        if (auto ready = self->handler(self->readyHandler_))
            ready(encoding);
    });
    return client;
}

LspClient::~LspClient()
{
    shutdown();
    if (reader_.joinable())
        reader_.join();
}

void LspClient::onReady(std::function<void(const std::string&)> handler)
{
    std::lock_guard lock(handlersMutex_);
    readyHandler_ = std::move(handler);
}

void LspClient::onDiagnostics(std::function<void(const std::string&, std::vector<Diagnostic>)> handler)
{
    std::lock_guard lock(handlersMutex_);
    diagnosticsHandler_ = std::move(handler);
}

void LspClient::onLog(std::function<void(const std::string&)> handler)
{
    std::lock_guard lock(handlersMutex_);
    logHandler_ = std::move(handler);
}

void LspClient::onProgress(std::function<void(const LspProgress&)> handler)
{
    std::lock_guard lock(handlersMutex_);
    progressHandler_ = std::move(handler);
}

void LspClient::onApplyEdit(std::function<void(const Json&, ApplyReply)> handler)
{
    std::lock_guard lock(handlersMutex_);
    applyEditHandler_ = std::move(handler);
}

void LspClient::onExit(std::function<void(bool)> handler)
{
    std::lock_guard lock(handlersMutex_);
    exitHandler_ = std::move(handler);
}

bool LspClient::supports(const std::string& capability) const
{
    std::lock_guard lock(handlersMutex_);
    const auto it = capabilities_.find(capability);
    return it != capabilities_.end() && !it->is_null() && !(it->is_boolean() && !it->get<bool>());
}

std::size_t LspClient::pendingRequests() const
{
    std::lock_guard lock(handlersMutex_);
    return pending_.size();
}

void LspClient::send(const Json& message)
{
    const std::string body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    const std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::lock_guard lock(writeMutex_);
    process_->write(frame);
}

int LspClient::request(const std::string& method, Json params, ResultHandler result, ErrorHandler error)
{
    int id = 0;
    {
        std::lock_guard lock(handlersMutex_);
        id = nextId_++;
        pending_[id] = {std::move(result), std::move(error)};
    }
    send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
    return id;
}

void LspClient::cancel(int id)
{
    {
        std::lock_guard lock(handlersMutex_);
        if (pending_.erase(id) == 0)
            return;
    }
    notify("$/cancelRequest", {{"id", id}});
}

void LspClient::notify(const std::string& method, Json params)
{
    send({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
}

void LspClient::didOpen(const std::string& uri, const std::string& languageId, const std::string& text)
{
    versions_[uri] = 1;
    notify("textDocument/didOpen",
           {{"textDocument", {{"uri", uri}, {"languageId", languageId}, {"version", 1}, {"text", text}}}});
}

void LspClient::didChange(const std::string& uri, const std::string& text)
{
    const int version = ++versions_[uri];
    notify("textDocument/didChange", {{"textDocument", {{"uri", uri}, {"version", version}}},
                                      {"contentChanges", Json::array({{{"text", text}}})}});
}

void LspClient::didChange(const std::string& uri, const std::vector<LspTextChange>& changes)
{
    if (changes.empty())
        return;
    Json list = Json::array();
    for (const LspTextChange& c : changes)
        list.push_back({{"range", {{"start", json(c.range.start)}, {"end", json(c.range.end)}}}, {"text", c.text}});
    const int version = ++versions_[uri];
    notify("textDocument/didChange",
           {{"textDocument", {{"uri", uri}, {"version", version}}}, {"contentChanges", std::move(list)}});
}

void LspClient::didSave(const std::string& uri, const std::string& text)
{
    Json params = {{"textDocument", {{"uri", uri}}}};
    // Only if the server asked for the text with the save
    bool includeText = false;
    {
        std::lock_guard lock(handlersMutex_);
        const Json sync = capabilities_.value("textDocumentSync", Json());
        if (sync.is_object() && sync.contains("save") && sync["save"].is_object())
            includeText = sync["save"].value("includeText", false);
    }
    if (includeText)
        params["text"] = text;
    notify("textDocument/didSave", std::move(params));
}

void LspClient::didClose(const std::string& uri)
{
    versions_.erase(uri);
    {
        std::lock_guard lock(handlersMutex_);
        pulls_.erase(uri);
    }
    notify("textDocument/didClose", {{"textDocument", {{"uri", uri}}}});
}

void LspClient::shutdown()
{
    if (stopping_.exchange(true) || !process_)
        return;
    if (ready_) {
        send({{"jsonrpc", "2.0"}, {"id", 0}, {"method", "shutdown"}, {"params", nullptr}});
        notify("exit", nullptr);
    }
    process_->stop(1500);
}

void LspClient::readLoop()
{
    std::string data;
    char chunk[16384];
    for (;;) {
        const std::size_t got = process_->read(chunk, sizeof chunk);
        if (got == 0)
            break;
        data.append(chunk, got);
        for (;;) {
            const std::size_t headerEnd = data.find("\r\n\r\n");
            if (headerEnd == std::string::npos)
                break;
            std::size_t length = 0;
            const std::size_t at = data.find("Content-Length:");
            if (at != std::string::npos && at < headerEnd) {
                try {
                    length = std::stoul(data.substr(at + 15, headerEnd - at - 15));
                } catch (const std::exception&) {
                    length = 0;
                }
            }
            if (data.size() < headerEnd + 4 + length)
                break;
            const std::string body = data.substr(headerEnd + 4, length);
            data.erase(0, headerEnd + 4 + length);
            Json message = Json::parse(body, nullptr, false);
            if (!message.is_discarded() && message.is_object()) {
                // A field of the wrong type throws in nlohmann::json; on this thread that would end the app
                try {
                    dispatch(message);
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "lsp: ignored a message CodeMan couldn't read: %s\n", e.what());
                }
            }
        }
    }
    // The server is gone: whatever was waiting won't be answered
    std::map<int, Pending> orphans;
    {
        std::lock_guard lock(handlersMutex_);
        orphans.swap(pending_);
    }
    const Json error = {{"code", -32097}, {"message", "the language server exited"}};
    for (auto& [id, pending] : orphans)
        if (pending.error)
            pending.error(error);
    ready_ = false;
    if (auto exited = handler(exitHandler_))
        exited(stopping_.load());
}

std::vector<Diagnostic> LspClient::parseDiagnostics(const Json& list)
{
    std::vector<Diagnostic> diagnostics;
    if (!list.is_array())
        return diagnostics;
    for (const Json& d : list) {
        if (!d.is_object() || !d.contains("range"))
            continue;
        Diagnostic diagnostic;
        diagnostic.start = position(d["range"].value("start", Json::object()));
        diagnostic.end = position(d["range"].value("end", Json::object()));
        diagnostic.severity = d.value("severity", 1);
        diagnostic.message = d.value("message", "");
        diagnostic.source = d.value("source", "");
        if (d.contains("code"))
            diagnostic.code = d["code"].is_string() ? d["code"].get<std::string>() : d["code"].dump();
        diagnostics.push_back(std::move(diagnostic));
    }
    return diagnostics;
}

void LspClient::onDiagnosticsRefresh(std::function<void()> handler)
{
    std::lock_guard lock(handlersMutex_);
    refreshHandler_ = std::move(handler);
}

void LspClient::pullDiagnostics(const std::string& uri)
{
    std::string previous;
    {
        std::lock_guard lock(handlersMutex_);
        Pull& pull = pulls_[uri];
        if (pull.out) {
            pull.again = true;
            return;
        }
        pull.out = true;
        previous = pull.resultId;
    }
    Json params = {{"textDocument", {{"uri", uri}}}};
    if (!previous.empty())
        params["previousResultId"] = previous;
    auto done = [this, uri](bool again) {
        {
            std::lock_guard lock(handlersMutex_);
            Pull& pull = pulls_[uri];
            pull.out = false;
            again = again || pull.again;
            pull.again = false;
        }
        if (again && !stopping_)
            pullDiagnostics(uri);
    };
    request(
        "textDocument/diagnostic", params,
        [this, uri, done](const Json& report) {
            // "full" has the items; "unchanged" says the last ones stand
            if (report.is_object() && report.value("kind", std::string()) == "full") {
                {
                    std::lock_guard lock(handlersMutex_);
                    pulls_[uri].resultId = report.value("resultId", std::string());
                }
                if (auto publish = handler(diagnosticsHandler_))
                    publish(uri, parseDiagnostics(report.value("items", Json::array())));
            }
            done(false);
        },
        [done](const Json& error) {
            // ServerCancelled (-32802) with retriggerRequest: ask again
            const bool retry = error.is_object() && error.value("code", 0) == -32802 &&
                               error.contains("data") && error["data"].is_object() && error["data"].value("retriggerRequest", true);
            done(retry);
        });
}

void LspClient::answer(const Json& id, const std::string& method, const Json& params)
{
    Json result = nullptr;
    if (method == "workspace/configuration" && params.contains("items")) {
        result = Json::array();
        for (const Json& item : params["items"]) {
            const std::string section = item.value("section", "");
            result.push_back(options_.settings.contains(section) ? options_.settings[section] : Json(nullptr));
        }
    } else if (method == "workspace/workspaceFolders") {
        const std::string root = fileUri(options_.rootPath.empty() ? fs::current_path().string() : options_.rootPath);
        result = Json::array({{{"uri", root}, {"name", fs::path(options_.rootPath).filename().string()}}});
    } else if (method == "workspace/diagnostic/refresh") {
        if (auto refresh = handler(refreshHandler_))
            refresh();
    } else if (method == "workspace/applyEdit") {
        if (auto apply = handler(applyEditHandler_)) {
            // Answered when the edit has been applied, on the UI thread
            apply(params.value("edit", Json::object()), [this, id](bool applied, const std::string& reason) {
                Json reply = {{"applied", applied}};
                if (!applied)
                    reply["failureReason"] = reason;
                send({{"jsonrpc", "2.0"}, {"id", id}, {"result", reply}});
            });
            return;
        }
        result = {{"applied", false}, {"failureReason", "nothing in CodeMan applies edits"}};
    } else if (method == "client/registerCapability" || method == "client/unregisterCapability") {
        // File watchers: kept to filter what filesChanged sends. Other registrations are taken and ignored
        const bool add = method == "client/registerCapability";
        // LSP's own spelling for the unregister list
        const Json list = params.value(add ? "registrations" : "unregisterations", Json::array());
        std::lock_guard lock(handlersMutex_);
        for (const Json& r : list) {
            if (!r.is_object() || r.value("method", "") != "workspace/didChangeWatchedFiles")
                continue;
            const std::string regId = r.value("id", "");
            if (!add) {
                watchers_.erase(regId);
                continue;
            }
            std::vector<Watcher>& watchers = watchers_[regId];
            const Json options = r.value("registerOptions", Json::object());
            for (const Json& w : options.value("watchers", Json::array())) {
                if (!w.is_object() || !w.contains("globPattern"))
                    continue;
                Watcher watcher;
                watcher.kinds = w.value("kind", 7);
                const Json& glob = w["globPattern"];
                if (glob.is_string()) {
                    watcher.glob = glob.get<std::string>();
                } else if (glob.is_object()) {
                    // A RelativePattern: a base (a folder's URI, or a WorkspaceFolder) and a pattern under it
                    watcher.glob = glob.value("pattern", "");
                    const Json base = glob.value("baseUri", Json());
                    const std::string baseUri = base.is_string() ? base.get<std::string>() : base.is_object() ? base.value("uri", "") : "";
                    watcher.base = uriPath(baseUri);
                }
                if (!watcher.glob.empty())
                    watchers.push_back(std::move(watcher));
            }
        }
    }
    // window/workDoneProgress/create, client/registerCapability and the rest: null says OK
    send({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
}

namespace {

/** [pattern] with its first {a,b} group expanded, recursively: every pattern it stands for */
void expandBraces(const std::string& pattern, std::vector<std::string>& out)
{
    const std::size_t open = pattern.find('{');
    if (open == std::string::npos) {
        out.push_back(pattern);
        return;
    }
    int depth = 0;
    std::size_t close = std::string::npos;
    std::vector<std::size_t> commas;
    for (std::size_t i = open; i < pattern.size(); ++i) {
        if (pattern[i] == '{')
            ++depth;
        else if (pattern[i] == '}' && --depth == 0) {
            close = i;
            break;
        } else if (pattern[i] == ',' && depth == 1)
            commas.push_back(i);
    }
    if (close == std::string::npos) {
        out.push_back(pattern); // unbalanced: literal
        return;
    }
    std::size_t start = open + 1;
    commas.push_back(close);
    for (std::size_t comma : commas) {
        expandBraces(pattern.substr(0, open) + pattern.substr(start, comma - start) + pattern.substr(close + 1), out);
        start = comma + 1;
    }
}

bool matchGlob(std::string_view p, std::string_view s)
{
    while (!p.empty()) {
        if (p.starts_with("**")) {
            p.remove_prefix(2);
            const bool slash = p.starts_with("/");
            if (slash)
                p.remove_prefix(1);
            if (p.empty())
                return true;
            // "**/": nothing, or any number of whole segments. A "**" not followed by "/" matches anything at all
            for (std::size_t i = 0; i <= s.size(); ++i)
                if ((i == 0 || !slash || s[i - 1] == '/') && matchGlob(p, s.substr(i)))
                    return true;
            return false;
        }
        const char c = p.front();
        if (c == '*') {
            p.remove_prefix(1);
            for (std::size_t i = 0;; ++i) {
                if (matchGlob(p, s.substr(i)))
                    return true;
                if (i >= s.size() || s[i] == '/')
                    return false;
            }
        }
        if (s.empty())
            return false;
        if (c == '?') {
            if (s.front() == '/')
                return false;
        } else if (c == '[') {
            const std::size_t end = p.find(']', 1);
            if (end == std::string_view::npos) {
                if (s.front() != '[')
                    return false;
            } else {
                std::string_view set = p.substr(1, end - 1);
                const bool negate = !set.empty() && (set.front() == '!' || set.front() == '^');
                if (negate)
                    set.remove_prefix(1);
                bool in = false;
                for (std::size_t i = 0; i < set.size(); ++i) {
                    if (i + 2 < set.size() && set[i + 1] == '-') {
                        in = in || (set[i] <= s.front() && s.front() <= set[i + 2]);
                        i += 2;
                    } else {
                        in = in || set[i] == s.front();
                    }
                }
                if (in == negate || s.front() == '/')
                    return false;
                p.remove_prefix(end);
            }
        } else if (c != s.front()) {
            return false;
        }
        p.remove_prefix(1);
        s.remove_prefix(1);
    }
    return s.empty();
}

} // namespace

bool LspClient::globMatch(std::string_view pattern, std::string_view path)
{
    std::vector<std::string> patterns;
    expandBraces(std::string(pattern), patterns);
    for (const std::string& p : patterns)
        if (matchGlob(p, path))
            return true;
    return false;
}

std::size_t LspClient::filesChanged(const std::vector<std::pair<std::string, FileChange>>& changes)
{
    Json list = Json::array();
    {
        std::lock_guard lock(handlersMutex_);
        if (watchers_.empty())
            return 0;
        const std::string root = fs::path(options_.rootPath).generic_string();
        for (const auto& [path, change] : changes) {
            const std::string file = fs::path(path).generic_string();
            const int kind = change == FileChange::Created ? 1 : change == FileChange::Changed ? 2 : 4;
            bool watched = false;
            for (const auto& [regId, watchers] : watchers_) {
                for (const Watcher& w : watchers) {
                    if (!(w.kinds & kind))
                        continue;
                    // A relative pattern is under its base; a plain one is matched against the path under the root,
                    // and the whole path (an absolute glob)
                    const std::string base = w.base.empty() ? root : fs::path(w.base).generic_string();
                    std::string_view relative;
                    if (!base.empty() && file.size() > base.size() && file.starts_with(base) && file[base.size()] == '/')
                        relative = std::string_view(file).substr(base.size() + 1);
                    if ((!relative.empty() && globMatch(w.glob, relative)) || (w.base.empty() && globMatch(w.glob, file))) {
                        watched = true;
                        break;
                    }
                }
                if (watched)
                    break;
            }
            if (watched)
                list.push_back({{"uri", fileUri(path)}, {"type", int(change)}});
        }
    }
    if (!list.empty())
        notify("workspace/didChangeWatchedFiles", {{"changes", list}});
    return list.size();
}

void LspClient::dispatch(const Json& message)
{
    const bool hasId = message.contains("id") && !message["id"].is_null();
    const bool hasMethod = message.contains("method") && message["method"].is_string();

    // A response to one of ours
    if (hasId && !hasMethod) {
        if (!message["id"].is_number_integer())
            return;
        Pending pending;
        {
            std::lock_guard lock(handlersMutex_);
            auto it = pending_.find(message["id"].get<int>());
            if (it == pending_.end())
                return; // cancelled, or the shutdown request
            pending = std::move(it->second);
            pending_.erase(it);
        }
        if (message.contains("error")) {
            if (pending.error)
                pending.error(message["error"]);
            return;
        }
        if (pending.result)
            pending.result(message.value("result", Json()));
        return;
    }
    if (!hasMethod)
        return;

    const std::string method = message["method"].get<std::string>();
    const Json params = message.contains("params") ? message["params"] : Json::object();

    if (hasId) {
        answer(message["id"], method, params);
        return;
    }

    if (method == "textDocument/publishDiagnostics") {
        if (auto publish = handler(diagnosticsHandler_))
            publish(params.value("uri", ""), parseDiagnostics(params.value("diagnostics", Json::array())));
        return;
    }

    if (method == "$/progress" && params.contains("value") && params["value"].is_object()) {
        const Json& value = params["value"];
        LspProgress progress;
        progress.token = params.contains("token") ? (params["token"].is_string() ? params["token"].get<std::string>()
                                                                                 : params["token"].dump())
                                                  : "";
        progress.title = value.value("title", "");
        progress.message = value.value("message", "");
        if (value.contains("percentage") && value["percentage"].is_number())
            progress.percentage = int(value["percentage"].get<double>());
        progress.done = value.value("kind", "") == "end";
        if (auto report = handler(progressHandler_))
            report(progress);
        return;
    }

    if (method == "window/logMessage" || method == "window/showMessage") {
        if (auto log = handler(logHandler_))
            log(params.value("message", ""));
    }
}

} // namespace cm
