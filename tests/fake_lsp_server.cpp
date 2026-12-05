// A language server that knows nothing, for testing LspClient without clangd: it answers initialize (agreeing to
// UTF-8 positions), and answers every didOpen and didChange with one error on line 1 saying how long the text is
#include <nlohmann/json.hpp>

#include <cstdio>
#include <iostream>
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

void publish(const std::string& uri, const std::string& text)
{
    send({{"jsonrpc", "2.0"},
          {"method", "textDocument/publishDiagnostics"},
          {"params",
           {{"uri", uri},
            {"diagnostics", Json::array({{{"range", {{"start", {{"line", 1}, {"character", 2}}}, {"end", {{"line", 1}, {"character", 5}}}}},
                                          {"severity", 1},
                                          {"source", "fake"},
                                          {"message", "text is " + std::to_string(text.size()) + " bytes"}}})}}}});
}

} // namespace

int main()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Json message;
    while (readMessage(message)) {
        const std::string method = message.value("method", "");
        if (method == "initialize")
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", {{"capabilities", {{"positionEncoding", "utf-8"}, {"textDocumentSync", 1}}}}}});
        else if (method == "textDocument/didOpen")
            publish(message["params"]["textDocument"]["uri"], message["params"]["textDocument"]["text"]);
        else if (method == "textDocument/didChange")
            publish(message["params"]["textDocument"]["uri"], message["params"]["contentChanges"][0]["text"]);
        else if (method == "shutdown")
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", nullptr}});
        else if (method == "exit")
            return 0;
    }
    return 0;
}
