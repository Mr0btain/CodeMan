#include "DapClient.hpp"

#include "core/Process.hpp"
#include "core/Socket.hpp"

#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace cm {

std::unique_ptr<DapClient> DapClient::start(Options options)
{
    std::unique_ptr<DapClient> client(new DapClient());
    if (options.port > 0) {
        client->socket_ = TcpConnection::connectLocal(options.port);
        if (!client->socket_)
            return nullptr;
    } else {
        client->process_ = Process::start(options.command, ProcessOptions{.workingDir = options.workingDir,
                                                                          .tree = true,
                                                                          .environment = options.environment});
        if (!client->process_)
            return nullptr;
    }
    client->options_ = std::move(options);
    client->reader_ = std::thread([c = client.get()] { c->readLoop(); });
    return client;
}

DapClient::~DapClient()
{
    stop();
    if (reader_.joinable())
        reader_.join();
}

DapClient::Json DapClient::initializeArguments(const std::string& adapterId)
{
    return {{"clientID", "codeman"},
            {"clientName", "CodeMan"},
            {"adapterID", adapterId},
            {"locale", "en"},
            {"linesStartAt1", true},
            {"columnsStartAt1", true},
            {"pathFormat", "path"},
            {"supportsVariableType", true},
            {"supportsVariablePaging", false},
            {"supportsRunInTerminalRequest", false},
            {"supportsMemoryReferences", false},
            {"supportsProgressReporting", false},
            {"supportsInvalidatedEvent", true}};
}

namespace {

/** CODEMAN_DAP_LOG=<file>: every message, both ways, appended there (for working out what an adapter does) */
void logMessage(const char* direction, const std::string& body)
{
    static const char* path = std::getenv("CODEMAN_DAP_LOG");
    if (!path || !*path)
        return;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (FILE* f = std::fopen(path, "ab")) {
        std::fprintf(f, "%s %s\n", direction, body.c_str());
        std::fclose(f);
    }
}

} // namespace

void DapClient::send(Json message)
{
    const std::string body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    logMessage(">>", body);
    const std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::lock_guard lock(writeMutex_);
    if (socket_)
        socket_->write(frame);
    else if (process_)
        process_->write(frame);
}

int DapClient::request(const std::string& command, Json arguments, ResultHandler result, ErrorHandler error)
{
    int seq = 0;
    {
        std::lock_guard lock(pendingMutex_);
        if (exited_) {
            if (error)
                error("the debugger isn't running");
            return 0;
        }
        seq = nextSeq_++;
        pending_[seq] = {command, std::move(result), std::move(error)};
    }
    Json message = {{"seq", seq}, {"type", "request"}, {"command", command}};
    if (!arguments.is_null())
        message["arguments"] = std::move(arguments);
    send(std::move(message));
    return seq;
}

std::size_t DapClient::pendingRequests() const
{
    std::lock_guard lock(pendingMutex_);
    return pending_.size();
}

void DapClient::stop()
{
    if (stopping_.exchange(true))
        return;
    if (socket_)
        socket_->close();
    else if (process_)
        process_->terminate();
}

void DapClient::readLoop()
{
    std::string data;
    char chunk[16384];
    for (;;) {
        const std::size_t got = socket_ ? socket_->read(chunk, sizeof chunk) : process_->read(chunk, sizeof chunk);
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
                    std::fprintf(stderr, "dap: ignored a message CodeMan couldn't read: %s\n", e.what());
                }
            }
        }
    }
    if (process_)
        process_->wait();
    // The adapter is gone: whatever was waiting won't be answered
    std::map<int, Pending> orphans;
    {
        std::lock_guard lock(pendingMutex_);
        exited_ = true;
        orphans.swap(pending_);
    }
    for (auto& [seq, pending] : orphans)
        if (pending.error)
            pending.error("the debugger exited");
    if (options_.onExit)
        options_.onExit(stopping_.load());
}

void DapClient::dispatch(const Json& message)
{
    logMessage("<<", message.dump(-1, ' ', false, Json::error_handler_t::replace));
    const std::string type = message.value("type", std::string());
    if (type == "response") {
        Pending pending;
        {
            std::lock_guard lock(pendingMutex_);
            const auto it = pending_.find(message.value("request_seq", 0));
            if (it == pending_.end())
                return;
            pending = std::move(it->second);
            pending_.erase(it);
        }
        if (message.value("success", false)) {
            if (pending.result)
                pending.result(message.contains("body") && message["body"].is_object() ? message["body"] : Json::object());
        } else if (pending.error) {
            // The error's text: the message, or the body's formatted error
            std::string why = message.value("message", std::string());
            if (message.contains("body") && message["body"].is_object() && message["body"].contains("error") &&
                message["body"]["error"].is_object())
                why = message["body"]["error"].value("format", why);
            pending.error(why.empty() ? pending.command + " failed" : why);
        }
    } else if (type == "event") {
        if (options_.onEvent)
            options_.onEvent(message.value("event", std::string()),
                             message.contains("body") && message["body"].is_object() ? message["body"] : Json::object());
    } else if (type == "request") {
        const std::string command = message.value("command", std::string());
        Json body = options_.onRequest ? options_.onRequest(command, message.value("arguments", Json::object())) : Json();
        int seq = 0;
        {
            std::lock_guard lock(pendingMutex_);
            seq = nextSeq_++;
        }
        Json reply = {{"seq", seq},
                      {"type", "response"},
                      {"request_seq", message.value("seq", 0)},
                      {"command", command},
                      {"success", !body.is_null()}};
        if (body.is_null())
            reply["message"] = "CodeMan doesn't support " + command;
        else
            reply["body"] = std::move(body);
        send(std::move(reply));
    }
}

} // namespace cm
