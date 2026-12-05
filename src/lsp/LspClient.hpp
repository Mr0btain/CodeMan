#pragma once

// A Language Server Protocol client over a child process's stdio. Phase 0 covers starting, initialize, opening and
// changing documents (full text) and diagnostics; Phase 3 grows it into the full client.
//
// Handlers run on the client's reader thread. Pass work to the UI thread yourself (tmui::App::post).

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cm {

class Process;

struct LspPosition {
    int line = 0;
    int character = 0; // in the negotiated encoding's units: UTF-8 bytes when the server agreed, else UTF-16
};

struct Diagnostic {
    LspPosition start, end;
    int severity = 1; // 1 error, 2 warning, 3 information, 4 hint
    std::string message;
    std::string source;
};

class LspClient {
public:
    using Json = nlohmann::json;

    struct Options {
        std::vector<std::string> command; // {"clangd", "--background-index"}
        std::string rootPath;             // the project folder
    };

    /** Starts the server and sends initialize; null if the server couldn't start */
    static std::unique_ptr<LspClient> start(const Options& options);
    ~LspClient();

    /** Runs once the server has answered initialize; [encoding] is "utf-8" or "utf-16" */
    void onReady(std::function<void(const std::string& encoding)> handler);
    void onDiagnostics(std::function<void(const std::string& uri, std::vector<Diagnostic>)> handler);
    /** Server log lines and progress, for a status bar */
    void onLog(std::function<void(const std::string&)> handler);

    void didOpen(const std::string& uri, const std::string& languageId, const std::string& text);
    void didChange(const std::string& uri, const std::string& text);

    /** Sends shutdown and exit, then stops the process */
    void shutdown();

    bool ready() const { return ready_; }

    static std::string fileUri(const std::string& path);

private:
    LspClient() = default;

    void send(const Json& message);
    void request(const std::string& method, Json params, std::function<void(const Json& result)> handler);
    void notify(const std::string& method, Json params);
    void readLoop();
    void dispatch(const Json& message);

    std::unique_ptr<Process> process_;
    std::thread reader_;
    std::mutex writeMutex_;
    std::mutex handlersMutex_;
    int nextId_ = 1;
    std::map<int, std::function<void(const Json&)>> pending_;
    std::map<std::string, int> versions_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> stopping_{false};

    std::function<void(const std::string&)> readyHandler_;
    std::function<void(const std::string&, std::vector<Diagnostic>)> diagnosticsHandler_;
    std::function<void(const std::string&)> logHandler_;
};

} // namespace cm
