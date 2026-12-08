// A language server that knows nothing, for testing LspClient without clangd. It answers initialize (agreeing to UTF-8
// positions and incremental sync), keeps each document's text by applying changes, and answers every didOpen and
// didChange with one error on line 1 saying how long the text is. Also:
//   hover        "hover at <line>:<character>" as markdown
//   definition   the document's start, as a LocationLink
//   slow         never answered, so it can be cancelled ($/cancelRequest answers it with RequestCancelled)
//   crash        exits at once, without a reply
//   didOpen      also reports progress: begin, then end
//   workspace/executeCommand
//                asks the client to apply an edit (workspace/applyEdit), then answers with the client's reply
#include <nlohmann/json.hpp>

#include <cstdio>
#include <iostream>
#include <cstdlib>
#include <map>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using Json = nlohmann::json;

namespace {

bool readMessage(Json& out)
{
    std::size_t length = 0;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            break;
        if (line.rfind("Content-Length:", 0) == 0)
            length = std::stoul(line.substr(15));
    }
    if (!std::cin || length == 0)
        return false;
    std::string body(length, '\0');
    std::cin.read(body.data(), std::streamsize(length));
    out = Json::parse(body, nullptr, false);
    return !out.is_discarded();
}

void send(const Json& message)
{
    const std::string body = message.dump();
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}

// FAKE_LSP_PULL=1: diagnostics are pulled (textDocument/diagnostic), never published
bool pullMode = false;

Json diagnosticsOf(const std::string& text)
{
    return Json::array({{{"range", {{"start", {{"line", 1}, {"character", 2}}}, {"end", {{"line", 1}, {"character", 5}}}}},
                         {"severity", 1},
                         {"source", "fake"},
                         {"message", "text is " + std::to_string(text.size()) + " bytes"}}});
}

void publish(const std::string& uri, const std::string& text)
{
    if (pullMode)
        return;
    send({{"jsonrpc", "2.0"},
          {"method", "textDocument/publishDiagnostics"},
          {"params",
           {{"uri", uri},
            {"diagnostics", Json::array({{{"range", {{"start", {{"line", 1}, {"character", 2}}}, {"end", {{"line", 1}, {"character", 5}}}}},
                                          {"severity", 1},
                                          {"source", "fake"},
                                          {"message", "text is " + std::to_string(text.size()) + " bytes"}}})}}}});
}

std::map<std::string, std::string> documents;

/** The byte offset of a UTF-8 position */
std::size_t offsetOf(const std::string& text, const Json& position)
{
    std::size_t offset = 0;
    for (int line = position.value("line", 0); line > 0; --line) {
        const std::size_t next = text.find('\n', offset);
        if (next == std::string::npos)
            return text.size();
        offset = next + 1;
    }
    return std::min(text.size(), offset + std::size_t(position.value("character", 0)));
}

void progress(const std::string& kind)
{
    Json value = {{"kind", kind}};
    if (kind == "begin")
        value["title"] = "indexing";
    send({{"jsonrpc", "2.0"}, {"method", "$/progress"}, {"params", {{"token", "fake"}, {"value", value}}}});
}

} // namespace

int main()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    pullMode = std::getenv("FAKE_LSP_PULL") != nullptr;
    std::map<std::string, int> versions; // each document's changes, as its result id
    Json message;
    Json commandId; // the executeCommand waiting for the client's applyEdit reply
    Json watched = Json::array(); // the file changes the client has sent
    while (readMessage(message)) {
        const std::string method = message.value("method", "");
        if (method.empty() && message.value("id", Json()) == Json("apply-1")) {
            send({{"jsonrpc", "2.0"}, {"id", commandId}, {"result", message.value("result", Json())}});
            continue;
        }
        const Json params = message.value("params", Json::object());
        if (method == "initialize") {
            send({{"jsonrpc", "2.0"},
                  {"id", message["id"]},
                  {"result",
                   {{"capabilities",
                     {{"positionEncoding", "utf-8"},
                      {"textDocumentSync", {{"openClose", true}, {"change", 2}, {"save", {{"includeText", true}}}}},
                      {"hoverProvider", true},
                      {"definitionProvider", true},
                      {"diagnosticProvider", pullMode ? Json({{"interFileDependencies", false}, {"workspaceDiagnostics", false}}) : Json(false)}}}}}});
        } else if (method == "textDocument/diagnostic") {
            const std::string uri = params["textDocument"]["uri"];
            const std::string id = "r" + std::to_string(versions[uri]);
            // Unchanged since the result id the client has: say so
            if (params.value("previousResultId", std::string()) == id)
                send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", {{"kind", "unchanged"}, {"resultId", id}}}});
            else
                send({{"jsonrpc", "2.0"}, {"id", message["id"]},
                      {"result", {{"kind", "full"}, {"resultId", id}, {"items", diagnosticsOf(documents[uri])}}}});
        } else if (method == "codeman/refresh") {
            // The server asks the client to pull again
            send({{"jsonrpc", "2.0"}, {"id", "refresh-1"}, {"method", "workspace/diagnostic/refresh"}, {"params", nullptr}});
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", nullptr}});
        } else if (method == "textDocument/didOpen") {
            const std::string uri = params["textDocument"]["uri"];
            documents[uri] = params["textDocument"]["text"];
            progress("begin");
            publish(uri, documents[uri]);
            progress("end");
        } else if (method == "textDocument/didChange") {
            const std::string uri = params["textDocument"]["uri"];
            std::string& text = documents[uri];
            for (const Json& change : params["contentChanges"]) {
                if (!change.contains("range")) {
                    text = change["text"];
                    continue;
                }
                const std::size_t from = offsetOf(text, change["range"]["start"]);
                const std::size_t to = offsetOf(text, change["range"]["end"]);
                text.replace(from, to - from, change["text"].get<std::string>());
            }
            ++versions[params["textDocument"]["uri"].get<std::string>()];
            publish(uri, text);
        } else if (method == "textDocument/didClose") {
            documents.erase(params["textDocument"]["uri"].get<std::string>());
        } else if (method == "codeman/watch") {
            // For tests: the server asks to watch Kotlin files (every change) and pom.xml (created only)
            send({{"jsonrpc", "2.0"},
                  {"id", "register-1"},
                  {"method", "client/registerCapability"},
                  {"params",
                   {{"registrations",
                     Json::array({{{"id", "watch-1"},
                                   {"method", "workspace/didChangeWatchedFiles"},
                                   {"registerOptions",
                                    {{"watchers", Json::array({{{"globPattern", "**/*.{kt,kts}"}},
                                                               {{"globPattern", "**/pom.xml"}, {"kind", 1}}})}}}}})}}}});
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", nullptr}});
        } else if (method == "workspace/didChangeWatchedFiles") {
            for (const Json& change : params.value("changes", Json::array()))
                watched.push_back(change);
        } else if (method == "codeman/watched") {
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", watched}});
        } else if (method == "codeman/text") {
            // For tests: the server's copy of a document
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", documents[params.value("uri", "")]}});
        } else if (method == "textDocument/hover") {
            const Json& p = params["position"];
            send({{"jsonrpc", "2.0"},
                  {"id", message["id"]},
                  {"result",
                   {{"contents",
                     {{"kind", "markdown"},
                      {"value", "hover at " + std::to_string(p.value("line", 0)) + ":" + std::to_string(p.value("character", 0))}}}}}});
        } else if (method == "textDocument/definition") {
            const Json range = {{"start", {{"line", 0}, {"character", 4}}}, {"end", {{"line", 0}, {"character", 8}}}};
            send({{"jsonrpc", "2.0"},
                  {"id", message["id"]},
                  {"result", Json::array({{{"targetUri", params["textDocument"]["uri"]}, {"targetRange", range}, {"targetSelectionRange", range}}})}});
        } else if (method == "workspace/executeCommand") {
            commandId = message["id"];
            send({{"jsonrpc", "2.0"},
                  {"id", "apply-1"},
                  {"method", "workspace/applyEdit"},
                  {"params", {{"label", params.value("command", "")}, {"edit", {{"changes", Json::object()}}}}}});
        } else if (method == "slow") {
            // answered only when cancelled
        } else if (method == "$/cancelRequest") {
            send({{"jsonrpc", "2.0"}, {"id", params["id"]}, {"error", {{"code", -32800}, {"message", "cancelled"}}}});
        } else if (method == "crash") {
            return 3;
        } else if (method == "shutdown")
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", nullptr}});
        else if (method == "exit")
            return 0;
    }
    return 0;
}
