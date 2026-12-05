#include "LspClient.hpp"

#include "core/Process.hpp"

#include <cctype>
#include <cstdio>
#include <filesystem>

namespace cm {

namespace fs = std::filesystem;

std::string LspClient::fileUri(const std::string& path)
{
    std::string generic = fs::absolute(fs::path(path)).generic_string();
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

std::unique_ptr<LspClient> LspClient::start(const Options& options)
{
    auto process = Process::start(options.command, options.rootPath);
    if (!process)
        return nullptr;
    std::unique_ptr<LspClient> client(new LspClient());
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
                  {"synchronization", {{"didSave", true}}},
                  {"publishDiagnostics", {{"relatedInformation", false}}},
              }},
             {"window", {{"workDoneProgress", true}}},
         }},
    };
    LspClient* self = client.get();
    client->request("initialize", std::move(params), [self](const Json& result) {
        std::string encoding = "utf-16";
        if (result.contains("capabilities") && result["capabilities"].contains("positionEncoding"))
            encoding = result["capabilities"]["positionEncoding"].get<std::string>();
        // clangd before the 3.17 field: its own extension
        else if (result.contains("offsetEncoding"))
            encoding = result["offsetEncoding"].get<std::string>();
        self->notify("initialized", Json::object());
        self->ready_ = true;
        std::function<void(const std::string&)> handler;
        {
            std::lock_guard lock(self->handlersMutex_);
            handler = self->readyHandler_;
        }
        if (handler)
            handler(encoding);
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

void LspClient::send(const Json& message)
{
    const std::string body = message.dump();
    const std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::lock_guard lock(writeMutex_);
    process_->write(frame);
}

void LspClient::request(const std::string& method, Json params, std::function<void(const Json&)> handler)
{
    int id = 0;
    {
        std::lock_guard lock(handlersMutex_);
        id = nextId_++;
        pending_[id] = std::move(handler);
    }
    send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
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
            return;
        data.append(chunk, got);
        for (;;) {
            const std::size_t headerEnd = data.find("\r\n\r\n");
            if (headerEnd == std::string::npos)
                break;
            std::size_t length = 0;
            const std::size_t at = data.find("Content-Length:");
            if (at != std::string::npos && at < headerEnd)
                length = std::stoul(data.substr(at + 15, headerEnd - at - 15));
            if (data.size() < headerEnd + 4 + length)
                break;
            const std::string body = data.substr(headerEnd + 4, length);
            data.erase(0, headerEnd + 4 + length);
            Json message = Json::parse(body, nullptr, false);
            if (!message.is_discarded())
                dispatch(message);
        }
    }
}

void LspClient::dispatch(const Json& message)
{
    const bool hasId = message.contains("id") && !message["id"].is_null();
    const bool hasMethod = message.contains("method");

    // A response to one of ours
    if (hasId && !hasMethod) {
        if (!message["id"].is_number_integer())
            return;
        std::function<void(const Json&)> handler;
        {
            std::lock_guard lock(handlersMutex_);
            auto it = pending_.find(message["id"].get<int>());
            if (it == pending_.end())
                return;
            handler = std::move(it->second);
            pending_.erase(it);
        }
        if (message.contains("error")) {
            std::fprintf(stderr, "lsp: error %s\n", message["error"].dump().c_str());
            return;
        }
        if (handler)
            handler(message.value("result", Json()));
        return;
    }

    const std::string method = hasMethod ? message["method"].get<std::string>() : std::string();
    const Json& params = message.contains("params") ? message["params"] : Json();

    // A request from the server: answer the ones Phase 0 meets, refuse the rest politely
    if (hasId) {
        Json result = nullptr;
        if (method == "workspace/configuration" && params.contains("items"))
            result = Json::array_t(params["items"].size(), nullptr);
        send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", result}});
        return;
    }

    if (method == "textDocument/publishDiagnostics") {
        std::vector<Diagnostic> diagnostics;
        for (const Json& d : params.value("diagnostics", Json::array())) {
            Diagnostic diagnostic;
            diagnostic.start = {d["range"]["start"]["line"], d["range"]["start"]["character"]};
            diagnostic.end = {d["range"]["end"]["line"], d["range"]["end"]["character"]};
            diagnostic.severity = d.value("severity", 1);
            diagnostic.message = d.value("message", "");
            diagnostic.source = d.value("source", "");
            diagnostics.push_back(std::move(diagnostic));
        }
        std::function<void(const std::string&, std::vector<Diagnostic>)> handler;
        {
            std::lock_guard lock(handlersMutex_);
            handler = diagnosticsHandler_;
        }
        if (handler)
            handler(params.value("uri", ""), std::move(diagnostics));
        return;
    }

    std::string log;
    if (method == "window/logMessage" || method == "window/showMessage")
        log = params.value("message", "");
    else if (method == "$/progress" && params.contains("value"))
        log = params["value"].value("title", "") + " " + params["value"].value("message", "");
    if (!log.empty()) {
        std::function<void(const std::string&)> handler;
        {
            std::lock_guard lock(handlersMutex_);
            handler = logHandler_;
        }
        if (handler)
            handler(log);
    }
}

} // namespace cm
