#pragma once

// A Debug Adapter Protocol client over a child process's stdio (gdb -i=dap, lldb-dap): requests with their
// responses, events, the adapter's own requests (reverse requests), and noticing the adapter exit.
//
// The framing is LSP's (Content-Length headers, JSON bodies); the messages aren't JSON-RPC but DAP's own: requests
// carry seq, command and arguments; responses request_seq, success, message and body; events event and body.
//
// Handlers run on the client's reader thread. Pass work to the UI thread yourself (tmui::App::post). They're given
// to start(), so they're in place before the first message can arrive.

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cm {

class Process;
class TcpConnection;

class DapClient {
public:
    using Json = nlohmann::json;
    /** A response's body (an empty object when it had none) */
    using ResultHandler = std::function<void(const Json& body)>;
    /** Why a request failed: the response's message, or the adapter's exit */
    using ErrorHandler = std::function<void(const std::string& message)>;

    struct Options {
        /** The adapter to start; or, with [port], none: it's already listening there */
        std::vector<std::string> command;
        /** A port on this machine where an adapter listens (java-debug in JDT LS); 0: start [command] */
        int port = 0;
        std::string workingDir;
        std::vector<std::pair<std::string, std::string>> environment;
        /** An event: its name and body */
        std::function<void(const std::string& event, const Json& body)> onEvent;
        /**
         * A request from the adapter (runInTerminal, startDebugging). Return the response's body, or null to refuse
         * it. Without a handler every one is refused
         */
        std::function<Json(const std::string& command, const Json& arguments)> onRequest;
        /** The adapter's output ended: [expected] after stop(). Its stderr goes to CodeMan's */
        std::function<void(bool expected)> onExit;
    };

    /**
     * Starts the adapter, or connects to it on [Options::port]; null if it couldn't. Nothing is sent: initialize is the
     * caller's first request
     */
    static std::unique_ptr<DapClient> start(Options options);
    ~DapClient();

    DapClient(const DapClient&) = delete;
    DapClient& operator=(const DapClient&) = delete;

    /** Sends a request; returns its seq */
    int request(const std::string& command, Json arguments, ResultHandler result = {}, ErrorHandler error = {});
    /** Stops the adapter process, without asking (send disconnect first to ask) */
    void stop();

    bool running() const { return !exited_; }
    /** Requests sent and not yet answered */
    std::size_t pendingRequests() const;

    /** The initialize request's arguments, as CodeMan sends them: lines and columns from 1, paths not URIs */
    static Json initializeArguments(const std::string& adapterId);

private:
    DapClient() = default;

    void send(Json message);
    void readLoop();
    void dispatch(const Json& message);

    Options options_;
    std::unique_ptr<Process> process_;
    std::unique_ptr<TcpConnection> socket_;
    std::thread reader_;
    std::mutex writeMutex_;
    mutable std::mutex pendingMutex_;
    int nextSeq_ = 1;
    struct Pending {
        std::string command;
        ResultHandler result;
        ErrorHandler error;
    };
    std::map<int, Pending> pending_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> exited_{false};
};

} // namespace cm
