#pragma once

// A Language Server Protocol client over a child process's stdio: initialize, document sync (full or incremental),
// requests with results, errors and cancelling, diagnostics, progress, and noticing the server exit.
//
// Handlers run on the client's reader thread. Pass work to the UI thread yourself (tmui::App::post).

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cm {

class Process;

struct LspPosition {
    int line = 0;
    int character = 0; // in the negotiated encoding's units: UTF-8 bytes when the server agreed, else UTF-16
    bool operator==(const LspPosition&) const = default;
};

struct LspRange {
    LspPosition start, end;
    bool operator==(const LspRange&) const = default;
};

struct LspTextEdit {
    LspRange range;
    std::string newText;
};

struct LspLocation {
    std::string uri;
    LspRange range;
};

/** One change for incremental sync: [range] in the text as it was before this change */
struct LspTextChange {
    LspRange range;
    std::string text;
};

struct Diagnostic {
    LspPosition start, end;
    int severity = 1; // 1 error, 2 warning, 3 information, 4 hint
    std::string message;
    std::string source;
    std::string code;
};

/** $/progress: work the server reports (clangd's background indexing) */
struct LspProgress {
    std::string token;
    std::string title;
    std::string message;
    int percentage = -1;
    bool done = false;
};

class LspClient {
public:
    using Json = nlohmann::json;

    struct Options {
        std::vector<std::string> command; // {"clangd", "--background-index"}
        std::string rootPath;             // the project folder
        Json initializationOptions;
        /** Answers workspace/configuration, by section ("clangd" -> its object) */
        Json settings = Json::object();
        /** Environment variables set over ours for the server (kotlin-lsp's folders) */
        std::vector<std::pair<std::string, std::string>> environment;
    };

    /** Starts the server and sends initialize; null if the server couldn't start */
    static std::unique_ptr<LspClient> start(const Options& options);
    ~LspClient();

    /** Runs once the server has answered initialize; [encoding] is "utf-8" or "utf-16" */
    void onReady(std::function<void(const std::string& encoding)> handler);
    void onDiagnostics(std::function<void(const std::string& uri, std::vector<Diagnostic>)> handler);
    /** Server log lines, for a log */
    void onLog(std::function<void(const std::string&)> handler);
    void onProgress(std::function<void(const LspProgress&)> handler);
    /** The server's output ended: [expected] when shutdown() asked for it, false when it crashed or quit */
    void onExit(std::function<void(bool expected)> handler);
    /** What workspace/applyEdit replies: applied, or why not */
    using ApplyReply = std::function<void(bool applied, const std::string& failureReason)>;
    /**
     * The server asks to change files (after a command it ran, like clangd's tweaks). [handler] runs on the reader
     * thread and must call the reply once, from any thread. Without a handler the answer is "not applied"
     */
    void onApplyEdit(std::function<void(const Json& edit, ApplyReply reply)> handler);

    using ResultHandler = std::function<void(const Json& result)>;
    /** [error] gets the error object ({code, message}); a server that exits fails every request still waiting */
    using ErrorHandler = std::function<void(const Json& error)>;
    /** Sends a request; returns its id for cancel() */
    int request(const std::string& method, Json params, ResultHandler result, ErrorHandler error = {});
    /** Forgets the request's handlers and tells the server ($/cancelRequest) */
    void cancel(int id);
    void notify(const std::string& method, Json params);

    void didOpen(const std::string& uri, const std::string& languageId, const std::string& text);
    /** The whole text */
    void didChange(const std::string& uri, const std::string& text);
    /** Changes in order, each against the text the ones before it left; when syncKind() is 2 */
    void didChange(const std::string& uri, const std::vector<LspTextChange>& changes);
    void didSave(const std::string& uri, const std::string& text);

    /** A file's change on disk, for workspace/didChangeWatchedFiles: LSP's FileChangeType */
    enum class FileChange { Created = 1, Changed = 2, Deleted = 3 };
    /**
     * Tells the server of files changed on disk, those it asked to watch (client/registerCapability for
     * workspace/didChangeWatchedFiles, by glob pattern and kind); nothing if it watches none of them. Returns how many
     * were sent
     */
    std::size_t filesChanged(const std::vector<std::pair<std::string, FileChange>>& changes);
    /**
     * An LSP glob ("**\/*.{kt,kts}"): * and ? within a path segment, ** across segments, {a,b} alternatives, [a-z]
     * and [!a] classes. [path] is relative to the pattern's base, with forward slashes
     */
    static bool globMatch(std::string_view pattern, std::string_view path);
    void didClose(const std::string& uri);

    /**
     * Pull diagnostics (textDocument/diagnostic), for a server that has diagnosticProvider (kotlin-lsp) and doesn't
     * publish them: asks for [uri]'s, which arrive through onDiagnostics like published ones. One request per document
     * at a time; asked again while one is out, it asks again once that's answered
     */
    void pullDiagnostics(const std::string& uri);
    bool pullsDiagnostics() const { return supports("diagnosticProvider"); }
    /** The server asks for every document's diagnostics again (workspace/diagnostic/refresh) */
    void onDiagnosticsRefresh(std::function<void()> handler);

    /** Sends shutdown and exit, then stops the process */
    void shutdown();

    bool ready() const { return ready_; }
    /** The server's capabilities from initialize; empty until ready() */
    const Json& capabilities() const { return capabilities_; }
    /** A capability that's present and not false ("hoverProvider", "definitionProvider") */
    bool supports(const std::string& capability) const;
    /** textDocumentSync's change kind: 0 none, 1 full text, 2 incremental */
    int syncKind() const { return syncKind_; }
    bool utf8() const { return utf8_; }
    /** Requests sent and not yet answered */
    std::size_t pendingRequests() const;

    static std::string fileUri(const std::string& path);
    /** The local path of a file: URI, or empty for other schemes */
    static std::string uriPath(const std::string& uri);

private:
    LspClient() = default;

    void send(const Json& message);
    void readLoop();
    void dispatch(const Json& message);
    void answer(const Json& id, const std::string& method, const Json& params);
    static std::vector<Diagnostic> parseDiagnostics(const Json& list);
    template <typename Handler>
    Handler handler(const Handler& member)
    {
        std::lock_guard lock(handlersMutex_);
        return member;
    }

    Options options_;
    std::unique_ptr<Process> process_;
    std::thread reader_;
    std::mutex writeMutex_;
    mutable std::mutex handlersMutex_;
    /** The server's file watchers, by registration id: a base folder (empty: anywhere), a glob, and kinds (1|2|4) */
    struct Watcher {
        std::string base;
        std::string glob;
        int kinds = 7;
    };
    std::map<std::string, std::vector<Watcher>> watchers_; // under handlersMutex_
    int nextId_ = 1;
    struct Pending {
        ResultHandler result;
        ErrorHandler error;
    };
    std::map<int, Pending> pending_;
    std::map<std::string, int> versions_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> stopping_{false};
    Json capabilities_ = Json::object();
    int syncKind_ = 1;
    bool utf8_ = false;

    std::function<void(const std::string&)> readyHandler_;
    std::function<void(const std::string&, std::vector<Diagnostic>)> diagnosticsHandler_;
    std::function<void(const std::string&)> logHandler_;
    std::function<void(const LspProgress&)> progressHandler_;
    std::function<void(bool)> exitHandler_;
    std::function<void(const Json&, ApplyReply)> applyEditHandler_;
    std::function<void()> refreshHandler_;
    // Pull diagnostics: each document's last result id, and whether one is out (and wanted again)
    struct Pull {
        std::string resultId;
        bool out = false;
        bool again = false;
    };
    std::map<std::string, Pull> pulls_; // under handlersMutex_
};

} // namespace cm
