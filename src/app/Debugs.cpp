#include "Debugs.hpp"

#include "Builds.hpp"
#include "Runs.hpp"

#include "core/Processes.hpp"
#include "core/Settings.hpp"
#include "ext/Packs.hpp"
#include "ext/ServerInstall.hpp"
#include "lsp/LspClient.hpp"

#include <tmui/App.hpp>

namespace cm {

namespace fs = std::filesystem;
using Json = DapClient::Json;

namespace {

const char kSeparator = '\x1f';

std::string text(const Json& json, const char* key)
{
    const auto it = json.find(key);
    return it != json.end() && it->is_string() ? it->get<std::string>() : std::string();
}

/** A frame's source path: a path, or a file: URI (kotlin-lsp's, though paths were asked for); empty for none */
fs::path framePath(const std::string& path)
{
    if (path.empty())
        return {};
    if (path.starts_with("file:"))
        return fs::path(LspClient::uriPath(path)).lexically_normal();
    return fs::path(path).lexically_normal();
}

int number(const Json& json, const char* key, int fallback = 0)
{
    const auto it = json.find(key);
    return it != json.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

Debugs::Variable variableOf(const Json& v)
{
    Debugs::Variable out;
    out.name = text(v, "name");
    out.value = v.contains("value") ? text(v, "value") : text(v, "result");
    out.type = text(v, "type");
    out.reference = number(v, "variablesReference");
    // Registers are many and seldom wanted: closed until opened, whether or not the adapter calls them expensive
    out.expensive = v.value("expensive", false) || text(v, "presentationHint") == "registers";
    return out;
}

} // namespace

Debugs::Debugs(tmui::App& app, Builds& builds, Runs& runs, Settings& settings, Breakpoints& breakpoints)
    : app_(app), builds_(builds), runs_(runs), settings_(settings), breakpoints_(breakpoints)
{
}

Debugs::~Debugs()
{
    if (downloadThread_.joinable()) {
        *downloadCancel_ = true;
        downloadThread_.join();
    }
    alive_.reset();
    client_.reset();
    dying_.reset();
}

void Debugs::changed()
{
    if (onChange)
        onChange();
}

void Debugs::post(std::function<void()> work, bool atStop)
{
    app_.post([this, alive = std::weak_ptr<char>(alive_), generation = generation_, stop = stops_, atStop,
               work = std::move(work)] {
        if (alive.expired() || generation != generation_ || (atStop && stop != stops_))
            return;
        work();
    });
}

DapClient::ResultHandler Debugs::then(std::function<void(const Json&)> work, bool atStop)
{
    // Made on the UI thread, so the generation and stop are this session's and this stop's
    return [this, alive = std::weak_ptr<char>(alive_), generation = generation_, stop = stops_, atStop,
            work = std::move(work)](const Json& body) {
        app_.post([this, alive, generation, stop, atStop, work, body] {
            if (alive.expired() || generation != generation_ || (atStop && stop != stops_))
                return;
            work(body);
        });
    };
}

DapClient::ErrorHandler Debugs::orElse(std::function<void(const std::string&)> work, bool atStop)
{
    return [this, alive = std::weak_ptr<char>(alive_), generation = generation_, stop = stops_, atStop,
            work = std::move(work)](const std::string& why) {
        app_.post([this, alive, generation, stop, atStop, work, why] {
            if (alive.expired() || generation != generation_ || (atStop && stop != stops_))
                return;
            work(why);
        });
    };
}

void Debugs::line(const std::string& text, const std::string& tone)
{
    console_ += text;
    console_ += '\n';
    if (onLine)
        onLine(text, tone);
}

namespace {

/** The pack's downloadable adapter: CodeLLDB */
const DebugAdapterDef* downloadableAdapter()
{
    // C and C++'s: the java pack's java-debug is a JDT LS plugin, not an adapter that runs on its own
    for (const DebugAdapterDef* def : packRegistry().debugAdapters())
        if (def->download && std::find(def->languages.begin(), def->languages.end(), "cpp") != def->languages.end())
            return def;
    return nullptr;
}

} // namespace

std::optional<DebugAdapter> Debugs::findAdapter(DebugToolchain toolchain) const
{
    std::string downloaded;
    if (const DebugAdapterDef* def = downloadableAdapter())
        downloaded = installedProgram(def->id, def->download);
    return findDebugAdapter(settings_.getFromUser("debugger.adapter", std::string()),
                            settings_.getFromUser("debugger.path", std::string()), toolchain, downloaded);
}

void Debugs::missing(DebugToolchain toolchain)
{
    std::string text = "No debugger was found. ";
    if (!settings_.getFromUser("debugger.path", std::string()).empty())
        text = "The debugger in debugger.path wasn't found. ";
    else if (const std::string choice = settings_.getFromUser("debugger.adapter", std::string()); !choice.empty())
        text = "No " + choice + " was found (debugger.adapter). ";
    if (toolchain == DebugToolchain::Msvc)
        text += "Code MSVC built needs lldb-dap (from the LLVM installer) or CodeLLDB: gdb can't read its PDBs.";
    else
#ifdef __APPLE__
        text += "Install lldb-dap (xcode-select --install, or brew install llvm), or set debugger.path.";
#else
        text += "Install gdb (14 or newer) or lldb-dap, or set debugger.path in your settings.";
#endif
    if (const std::string offer = downloadable(); !offer.empty())
        text += " Or download " + offer + ".";
    if (onMissing)
        onMissing(text);
    else if (onMessage)
        onMessage(text);
}

std::string Debugs::downloadable() const
{
    const DebugAdapterDef* def = downloadableAdapter();
    if (!def || serverInstallRoot().empty() || !installedProgram(def->id, def->download).empty())
        return {};
    std::string text = def->name + " " + def->download->version;
    if (def->download->size > 0)
        text += " (" + std::to_string((def->download->size + 500'000) / 1'000'000) + " MB)";
    return text;
}

void Debugs::download()
{
    const DebugAdapterDef* def = downloadableAdapter();
    if (!def || downloading() || downloadable().empty())
        return;
    downloadCancel_ = std::make_shared<std::atomic<bool>>(false);
    downloadProgress_ = "Downloading " + def->name;
    changed();
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive](std::function<void()> work) {
        app_.post([alive, work = std::move(work)] {
            if (!alive.expired())
                work();
        });
    };
    // The definition outlives the thread: the registry keeps it
    downloadThread_ = std::thread([this, def, post, cancel = downloadCancel_] {
        int shown = -1;
        const InstallResult result = installDownload(
            def->name, def->id, def->download,
            [&](const InstallProgress& p) {
                const int percent = p.extracting ? 101 : p.total ? int(std::min<std::uint64_t>(100, p.bytes * 100 / p.total)) : 0;
                if (percent == shown)
                    return;
                shown = percent;
                post([this, name = def->name, percent] {
                    downloadProgress_ = percent > 100 ? "Unpacking " + name : "Downloading " + name + ": " + std::to_string(percent) + "%";
                    changed();
                });
            },
            *cancel);
        post([this, result, cancelled = cancel->load()] {
            if (downloadThread_.joinable())
                downloadThread_.join(); // this was its last word
            downloadProgress_.clear();
            changed();
            if (onDownloaded)
                onDownloaded(result.ok, result.ok || cancelled ? std::string() : result.error);
        });
    });
}

void Debugs::cancelDownload()
{
    if (downloadCancel_)
        *downloadCancel_ = true;
}

bool Debugs::debug(const RunConfiguration& config, const fs::path& projectRoot, DebugToolchain toolchain)
{
    const std::optional<DebugAdapter> adapter = findAdapter(toolchain);
    if (!adapter) {
        missing(toolchain);
        return false;
    }
    if (busy())
        stop();
    adapter_ = *adapter;
    adapterName_ = adapter_.id;
    config_ = config;
    current_ = config.name;
    root_ = projectRoot;
    toolchain_ = toolchain;
    console_.clear();
    partial_.clear();
    exitCode_ = 0;
    haveExitCode_ = false;
    if (onStart)
        onStart();
    attached_ = false;
    attaching_ = false;
    if (config.buildFirst) {
        if (!builds_.build(config.target, BuildAction::Build)) {
            state_ = State::Failed;
            changed();
            return false;
        }
        line("Building " + config.target + " first…", "note");
        state_ = State::Building;
        changed();
        return true;
    }
    launch();
    return true;
}

void Debugs::buildFinished(bool ok)
{
    if (state_ != State::Building)
        return;
    if (!ok) {
        line("The build failed, so " + current_ + " wasn't debugged. Its errors are in the Build window.", "error");
        ++sessions_;
        state_ = State::Failed;
        changed();
        return;
    }
    launch();
}

bool Debugs::debugJava(const RunConfiguration& config, const fs::path& projectRoot, int port, Json launch,
                       const std::string& adapterId, const std::string& adapterName)
{
    const std::string shown = "java " + launch.value("mainClass", std::string());
    const bool started = begin(config, projectRoot, DebugAdapter{DebugAdapter::Kind::Java, adapterId, {}, port},
                               std::move(launch), adapterName, shown);
    if (!started)
        line("Couldn't connect to " + adapterName + " on port " + std::to_string(port), "error");
    return started;
}

bool Debugs::debugWith(const std::string& name, const fs::path& projectRoot, DebugAdapter adapter, Json launch,
                       const std::string& adapterName)
{
    RunConfiguration config;
    config.name = name;
    const std::string program = adapter.command.empty() ? std::string() : adapter.command.front();
    const bool started = begin(config, projectRoot, std::move(adapter), std::move(launch), adapterName, name);
    if (!started)
        line(adapterName + " didn't start (" + program + ")", "error");
    return started;
}

bool Debugs::begin(const RunConfiguration& config, const fs::path& projectRoot, DebugAdapter adapter, Json launch,
                   const std::string& adapterName, const std::string& shown)
{
    if (busy())
        stop();
    adapter_ = std::move(adapter);
    adapterName_ = adapterName;
    config_ = config;
    current_ = config.name;
    root_ = projectRoot;
    console_.clear();
    partial_.clear();
    exitCode_ = 0;
    haveExitCode_ = false;
    attached_ = false;
    attaching_ = false;
    if (onStart)
        onStart();
    const bool started = startAdapter(projectRoot, [this, launch, shown] {
        line("$ " + shown, "note");
        client_->request("launch", launch,
                         then([this](const Json&) {
                             if (state_ == State::Starting) {
                                 state_ = State::Running;
                                 changed();
                             }
                         }),
                         orElse([this](const std::string& why) { ended(adapterName_ + " couldn't start the program: " + why); }));
    });
    if (!started) {
        ++sessions_;
        state_ = State::Failed;
        changed();
    }
    return started;
}

bool Debugs::startAdapter(const fs::path& dir, std::function<void()> next)
{
    ++generation_;
    dying_.reset();
    threads_.clear();
    thread_ = 0;
    frames_.clear();
    frame_ = -1;
    scopes_.clear();
    children_.clear();
    loading_.clear();
    breakpointIds_.clear();
    functionIds_.clear();
    exceptionIds_.clear();
    configured_ = false;
    cursorSet_ = false;
    cursorId_ = -1;
    jumping_ = false;
    capabilities_ = Json::object();

    std::string shown = "$";
    for (const std::string& arg : adapter_.command)
        shown += " " + arg;
    line(adapter_.port ? adapterName_ + ", on port " + std::to_string(adapter_.port) : shown, "note");
    // The handlers run on the reader thread: they post, and drop what an earlier session sends
    DapClient::Options options;
    options.command = adapter_.command;
    options.port = adapter_.port;
    options.workingDir = dir.string();
    const int generation = generation_;
    const std::weak_ptr<char> alive = alive_;
    options.onEvent = [this, alive, generation](const std::string& name, const Json& body) {
        app_.post([this, alive, generation, name, body] {
            if (!alive.expired() && generation == generation_)
                event(name, body);
        });
    };
    options.onExit = [this, alive, generation](bool expected) {
        app_.post([this, alive, generation, expected] {
            if (alive.expired() || generation != generation_ || expected)
                return;
            const bool early = state_ == State::Starting && !configured_;
            ended(!early ? "The debugger exited."
                  : adapter_.kind == DebugAdapter::Kind::Gdb
                      ? "The debugger exited before the program started. gdb needs version 14 or newer for DAP."
                      : adapterName_ + " exited before the program started.");
        });
    };
    client_ = DapClient::start(std::move(options));
    if (!client_)
        return false;
    state_ = State::Starting;
    changed();
    client_->request("initialize", DapClient::initializeArguments(adapter_.id), then([this, next](const Json& body) {
                         capabilities_ = body;
                         next();
                     }),
                     orElse([this](const std::string& why) { ended("The debugger didn't initialize: " + why); }));
    return true;
}

void Debugs::launch()
{
    auto fail = [&](const std::string& why) {
        line(why, "error");
        ++sessions_;
        state_ = State::Failed;
        changed();
    };
    std::string why;
    const fs::path executable = runs_.executable(config_, why);
    if (executable.empty())
        return fail(why);
    const fs::path dir = runWorkingDir(config_, root_, executable);

    std::vector<std::string> args = splitArguments(config_.arguments);
    Json launch = launchArguments(adapter_.kind, executable, args, dir, runs_.environment(config_));
    std::string command = executable.string();
    for (const std::string& arg : args)
        command += " " + (arg.find(' ') == std::string::npos ? arg : "\"" + arg + "\"");
    const bool started = startAdapter(dir, [this, launch, command] {
        line("$ " + command, "note");
        client_->request("launch", launch,
                         then([this](const Json&) {
                             if (state_ == State::Starting) {
                                 state_ = State::Running;
                                 changed();
                             }
                         }),
                         orElse([this](const std::string& why) { ended("The debugger couldn't start the program: " + why); }));
    });
    if (!started)
        fail(adapter_.command.front() + " didn't start");
}

bool Debugs::attach(int pid, const std::string& name, const fs::path& program, const fs::path& projectRoot,
                    DebugToolchain toolchain)
{
    const std::optional<DebugAdapter> adapter = findAdapter(toolchain);
    if (!adapter) {
        missing(toolchain);
        return false;
    }
    if (busy())
        stop();
    adapter_ = *adapter;
    adapterName_ = adapter_.id;
    config_ = {};
    current_ = name + " (" + std::to_string(pid) + ")";
    root_ = projectRoot;
    toolchain_ = toolchain;
    console_.clear();
    partial_.clear();
    exitCode_ = 0;
    haveExitCode_ = false;
    attached_ = true;
    attaching_ = true;
    if (onStart)
        onStart();
    const Json arguments = attachArguments(adapter_.kind, pid, program);
    const bool started = startAdapter(root_, [this, arguments, pid] {
        line("Attaching to process " + std::to_string(pid) + "…", "note");
        client_->request("attach", arguments,
                         then([this](const Json&) {
                             if (state_ == State::Starting) {
                                 state_ = State::Running;
                                 changed();
                             }
                         }),
                         orElse([this](const std::string& why) {
                             ended("The debugger couldn't attach: " + why);
                             if (const std::string restriction = attachRestriction(); !restriction.empty())
                                 line(restriction, "note");
                         }));
    });
    if (!started) {
        line(adapter_.command.front() + " didn't start", "error");
        ++sessions_;
        state_ = State::Failed;
        changed();
        return false;
    }
    return true;
}

void Debugs::configure()
{
    if (!client_ || configured_)
        return;
    configured_ = true;
    for (const fs::path& file : breakpoints_.files())
        sendBreakpoints(file);
    if (!breakpoints_.functions().empty())
        sendFunctionBreakpoints();
    if (capabilities_.contains("exceptionBreakpointFilters"))
        sendExceptionBreakpoints();
    if (capabilities_.value("supportsConfigurationDoneRequest", false))
        client_->request("configurationDone", Json::object());
}

namespace {

/** Each breakpoint's verified and message, from a setBreakpoints-like answer */
std::vector<std::pair<bool, std::string>> verifiedOf(const Json& list)
{
    std::vector<std::pair<bool, std::string>> out;
    if (!list.is_array())
        return out;
    for (const Json& b : list)
        out.emplace_back(b.value("verified", false), text(b, "message"));
    return out;
}

} // namespace

void Debugs::sendBreakpoints(const fs::path& file)
{
    if (!client_)
        return;
    Json list = Json::array();
    std::vector<int> lines;
    for (const LineBreakpoint* b : breakpoints_.in(file))
        if (b->enabled) {
            list.push_back(breakpointArguments(*b, adapter_.kind));
            lines.push_back(b->line);
        }
    // Run to Cursor's, last, unless a breakpoint of the file's own is on its line
    const bool cursor = cursorSet_ && cursorFile_ == file && std::find(lines.begin(), lines.end(), cursorLine_) == lines.end();
    if (cursor)
        list.push_back({{"line", cursorLine_ + 1}});
    client_->request("setBreakpoints",
                     {{"source", {{"path", file.string()}, {"name", file.filename().string()}}}, {"breakpoints", list}},
                     then([this, file, lines, cursor](const Json& body) {
                         const Json list = body.value("breakpoints", Json::array());
                         for (std::size_t i = 0; i < list.size() && list.is_array() && i < lines.size(); ++i)
                             if (list[i].contains("id"))
                                 breakpointIds_[number(list[i], "id")] = {file, lines[i]};
                         std::vector<std::pair<bool, std::string>> verified = verifiedOf(list);
                         if (cursor && list.is_array() && list.size() > lines.size()) {
                             cursorId_ = number(list[lines.size()], "id", -1);
                             verified.resize(lines.size());
                         }
                         breakpoints_.setVerified(file, verified);
                         if (onBreakpoints)
                             onBreakpoints();
                     }),
                     orElse([this](const std::string& why) { line("Couldn't set breakpoints: " + why, "error"); }));
}

void Debugs::sendFunctionBreakpoints()
{
    if (!client_)
        return;
    if (!capabilities_.value("supportsFunctionBreakpoints", false)) {
        if (!breakpoints_.functions().empty())
            line(adapter_.id + " can't stop at functions by name: the function breakpoints are left out.", "error");
        return;
    }
    Json list = Json::array();
    std::vector<std::string> names;
    for (const FunctionBreakpoint& b : breakpoints_.functions())
        if (b.enabled) {
            list.push_back(breakpointArguments(b, adapter_.kind));
            names.push_back(b.name);
        }
    client_->request("setFunctionBreakpoints", {{"breakpoints", list}}, then([this, names](const Json& body) {
                         const Json list = body.value("breakpoints", Json::array());
                         functionIds_.clear();
                         for (std::size_t i = 0; i < list.size() && list.is_array() && i < names.size(); ++i)
                             if (list[i].contains("id"))
                                 functionIds_[number(list[i], "id")] = names[i];
                         breakpoints_.setFunctionsVerified(verifiedOf(list));
                         if (onBreakpoints)
                             onBreakpoints();
                     }),
                     orElse([this](const std::string& why) { line("Couldn't set function breakpoints: " + why, "error"); }));
}

void Debugs::sendExceptionBreakpoints()
{
    if (!client_)
        return;
    const Json available = capabilities_.value("exceptionBreakpointFilters", Json::array());
    const std::vector<std::string> filters =
        exceptionFilters(available, breakpoints_.exceptionsThrown(), breakpoints_.exceptionsCaught());
    if (filters.empty() && (breakpoints_.exceptionsThrown() || breakpoints_.exceptionsCaught()))
        line(adapter_.id + " can't stop at C++ exceptions.", "error");
    client_->request("setExceptionBreakpoints", {{"filters", filters}}, then([this](const Json& body) {
                         exceptionIds_.clear();
                         for (const Json& b : body.value("breakpoints", Json::array()))
                             if (b.contains("id"))
                                 exceptionIds_.insert(number(b, "id"));
                     }),
                     orElse([this](const std::string& why) { line("Couldn't set exception breakpoints: " + why, "error"); }));
}

bool Debugs::configured() const
{
    return client_ && configured_ && client_->running();
}

void Debugs::breakpointsChanged(const fs::path& file)
{
    if (configured())
        sendBreakpoints(file);
}

void Debugs::functionBreakpointsChanged()
{
    if (configured())
        sendFunctionBreakpoints();
}

void Debugs::exceptionBreakpointsChanged()
{
    if (configured() && capabilities_.contains("exceptionBreakpointFilters"))
        sendExceptionBreakpoints();
}

void Debugs::event(const std::string& name, const Json& body)
{
    if (name == "initialized") {
        configure();
    } else if (name == "stopped") {
        int thread = number(body, "threadId", thread_);
        if (thread == 0 && !threads_.empty())
            thread = threads_.front().id;
        std::string reason = text(body, "reason");
        if (attaching_) {
            attaching_ = false;
            // Attaching stops the process (gdb says "attach"; others a signal or "entry"): it goes on as it was, unless
            // a breakpoint already stopped it
            if (reason != "breakpoint" && reason != "exception" && reason != "function breakpoint") {
                client_->request("continue", {{"threadId", thread == 0 ? 1 : thread}},
                                 {}, orElse([this](const std::string& why) { line("continue: " + why, "error"); }));
                state_ = State::Running;
                changed();
                return;
            }
        }
        // gdb says "breakpoint" for all of them: which one was hit tells
        bool atCursor = false;
        for (const Json& id : body.value("hitBreakpointIds", Json::array()))
            if (id.is_number_integer()) {
                if (exceptionIds_.count(id.get<int>()))
                    reason = "exception";
                else if (functionIds_.count(id.get<int>()) && reason == "breakpoint")
                    reason = "function breakpoint";
                else if (cursorSet_ && id.get<int>() == cursorId_ && !breakpointIds_.count(cursorId_))
                    atCursor = true;
            }
        if (atCursor && reason == "breakpoint")
            reason = "cursor";
        if (jumping_) {
            // gdb's jump stops at its temporary breakpoint, as a breakpoint
            jumping_ = false;
            if (reason == "breakpoint")
                reason = "goto";
        }
        // Run to Cursor's breakpoint goes at the first stop, wherever it was
        if (cursorSet_) {
            cursorSet_ = false;
            cursorId_ = -1;
            sendBreakpoints(cursorFile_);
        }
        if (reason == "exception" && !text(body, "text").empty())
            line("Exception: " + text(body, "text"), "error");
        stopped(thread, reason);
    } else if (name == "continued") {
        if (state_ == State::Paused) {
            state_ = State::Running;
            frames_.clear();
            frame_ = -1;
            scopes_.clear();
            if (onLocation)
                onLocation();
            changed();
        }
    } else if (name == "output") {
        output(text(body, "output"), text(body, "category"));
    } else if (name == "process") {
        if (state_ == State::Starting) {
            state_ = State::Running;
            changed();
        }
    } else if (name == "breakpoint") {
        const Json b = body.value("breakpoint", Json::object());
        const int id = number(b, "id", -1);
        if (const auto it = breakpointIds_.find(id); it != breakpointIds_.end())
            breakpoints_.setVerified(it->second.first, it->second.second, b.value("verified", false), text(b, "message"));
        else if (const auto f = functionIds_.find(id); f != functionIds_.end())
            breakpoints_.setFunctionVerified(f->second, b.value("verified", false), text(b, "message"));
        else
            return;
        if (onBreakpoints)
            onBreakpoints();
    } else if (name == "exited") {
        exitCode_ = number(body, "exitCode");
        haveExitCode_ = true;
    } else if (name == "terminated") {
        ended("");
    }
}

void Debugs::output(const std::string& chunk, const std::string& category)
{
    if (category == "telemetry")
        return;
    const std::string tone = category == "stderr" ? "error" : (category == "console" || category == "important") ? "note" : "";
    if (tone == "note") {
        // The debugger's own messages are whole: a logpoint's comes without a line break
        std::string whole = chunk;
        if (!whole.empty() && whole.back() != '\n')
            whole += '\n';
        for (std::size_t start = 0; start < whole.size();) {
            const std::size_t end = whole.find('\n', start);
            std::string text = whole.substr(start, end - start);
            if (!text.empty() && text.back() == '\r')
                text.pop_back();
            line(text, tone);
            start = end + 1;
        }
        return;
    }
    partial_ += chunk;
    std::size_t newline;
    while ((newline = partial_.find('\n')) != std::string::npos) {
        std::string text = partial_.substr(0, newline);
        partial_.erase(0, newline + 1);
        if (!text.empty() && text.back() == '\r')
            text.pop_back();
        // gdb marks its errors with an emoji (U+274C, U+FE0F) that the code font doesn't have
        static const std::string cross = "\xE2\x9D\x8C\xEF\xB8\x8F";
        if (text.rfind(cross, 0) == 0) {
            text.erase(0, cross.size());
            while (!text.empty() && text.front() == ' ')
                text.erase(0, 1);
        }
        line(text, tone);
    }
}

void Debugs::stopped(int thread, const std::string& reason)
{
    ++stops_; // what the last stop asked for is dropped from here on
    state_ = State::Paused;
    thread_ = thread;
    stopReason_ = reason;
    watchValues_.assign(watches_.size(), {});
    frames_.clear();
    frame_ = -1;
    scopes_.clear();
    children_.clear();
    loading_.clear();
    changed();
    client_->request("threads", Json::object(), then([this](const Json& body) {
                         threads_.clear();
                         for (const Json& t : body.value("threads", Json::array()))
                             threads_.push_back({number(t, "id"), text(t, "name")});
                         if (thread_ == 0 && !threads_.empty())
                             thread_ = threads_.front().id;
                         changed();
                     }, true));
    readFrames();
}

void Debugs::readFrames()
{
    if (!client_)
        return;
    const int thread = thread_;
    client_->request("stackTrace", {{"threadId", thread}, {"startFrame", 0}, {"levels", 200}},
                     then([this, thread](const Json& body) {
                         if (thread != thread_)
                             return; // another thread was chosen meanwhile
                         frames_.clear();
                         for (const Json& f : body.value("stackFrames", Json::array())) {
                             Frame frame;
                             frame.id = number(f, "id");
                             frame.name = text(f, "name");
                             // kotlin-lsp's: "at demo.MainKt.main(Main.kt:5)"
                             if (frame.name.starts_with("at "))
                                 frame.name.erase(0, 3);
                             const Json source = f.value("source", Json::object());
                             frame.file = framePath(text(source, "path"));
                             frame.line = number(f, "line");
                             frame.column = number(f, "column");
                             frames_.push_back(std::move(frame));
                         }
                         // The first frame with a source: a stop in a library without one shows its caller
                         frame_ = frames_.empty() ? -1 : 0;
                         for (std::size_t i = 0; i < frames_.size(); ++i)
                             if (!frames_[i].file.empty()) {
                                 frame_ = int(i);
                                 break;
                             }
                         readScopes();
                         readWatches();
                         if (onLocation)
                             onLocation();
                         changed();
                     }, true),
                     orElse([this](const std::string& why) { line("Couldn't read the stack: " + why, "error"); }, true));
}

void Debugs::selectFrame(int index)
{
    if (index < 0 || index >= int(frames_.size()) || index == frame_ || state_ != State::Paused)
        return;
    frame_ = index;
    scopes_.clear();
    children_.clear();
    loading_.clear();
    readScopes();
    readWatches();
    if (onLocation)
        onLocation();
    changed();
}

void Debugs::selectThread(int id)
{
    if (state_ != State::Paused || id == thread_)
        return;
    bool known = false;
    for (const Thread& t : threads_)
        known = known || t.id == id;
    if (!known)
        return;
    thread_ = id;
    frames_.clear();
    frame_ = -1;
    scopes_.clear();
    children_.clear();
    loading_.clear();
    readFrames();
    if (onLocation)
        onLocation();
    changed();
}

void Debugs::readScopes()
{
    if (!client_ || frame_ < 0)
        return;
    const int frameId = frames_[std::size_t(frame_)].id;
    client_->request("scopes", {{"frameId", frameId}}, then([this, frameId](const Json& body) {
                         if (frame_ < 0 || frames_[std::size_t(frame_)].id != frameId)
                             return; // another frame was chosen meanwhile
                         scopes_.clear();
                         for (const Json& s : body.value("scopes", Json::array()))
                             scopes_.push_back(variableOf(s));
                         for (const Variable& s : scopes_)
                             if (s.reference > 0 && (s.expensive ? expanded_.count(s.name) > 0 : !collapsedScopes_.count(s.name)))
                                 readVariables(s.reference, s.name);
                         changed();
                     }, true));
}

void Debugs::readVariables(int reference, const std::string& path)
{
    if (!client_ || reference <= 0 || loading_.count(reference) || children_.count(reference))
        return;
    loading_.insert(reference);
    client_->request("variables", {{"variablesReference", reference}},
                     then([this, reference, path](const Json& body) {
                         loading_.erase(reference);
                         std::vector<Variable>& children = children_[reference];
                         children.clear();
                         for (const Json& v : body.value("variables", Json::array()))
                             children.push_back(variableOf(v));
                         // What was open at the last stop opens again
                         for (const Variable& child : children)
                             if (child.reference > 0 && expanded_.count(path + kSeparator + child.name))
                                 readVariables(child.reference, path + kSeparator + child.name);
                         changed();
                     }, true),
                     orElse([this, reference](const std::string&) {
                         loading_.erase(reference);
                         children_[reference] = {};
                         changed();
                     }, true));
}

std::vector<Debugs::Row> Debugs::rows() const
{
    std::vector<Row> out;
    std::function<void(int, const std::string&, int)> addChildren = [&](int reference, const std::string& path, int depth) {
        const auto it = children_.find(reference);
        if (it == children_.end())
            return;
        for (const Variable& v : it->second) {
            Row row;
            row.path = path + kSeparator + v.name;
            row.depth = depth;
            row.variable = v;
            row.parent = reference;
            row.expanded = v.reference > 0 && expanded_.count(row.path) > 0;
            row.loading = row.expanded && !children_.count(v.reference);
            const std::string childPath = row.path;
            const bool open = row.expanded;
            out.push_back(std::move(row));
            if (open)
                addChildren(v.reference, childPath, depth + 1);
        }
    };
    if (!watches_.empty()) {
        Row row;
        row.path = watchesName;
        row.variable.name = watchesName;
        row.variable.reference = -1; // it opens and closes, but isn't read
        row.scope = true;
        row.expanded = !collapsedScopes_.count(watchesName);
        out.push_back(row);
        for (std::size_t i = 0; row.expanded && i < watches_.size(); ++i) {
            Row w;
            w.path = std::string(watchesName) + kSeparator + watches_[i];
            w.depth = 1;
            w.watch = int(i);
            if (i < watchValues_.size() && !watchValues_[i].name.empty())
                w.variable = watchValues_[i];
            w.variable.name = watches_[i];
            w.expanded = w.variable.reference > 0 && expanded_.count(w.path) > 0;
            w.loading = w.expanded && !children_.count(w.variable.reference);
            const bool open = w.expanded;
            const int reference = w.variable.reference;
            const std::string path = w.path;
            out.push_back(std::move(w));
            if (open)
                addChildren(reference, path, 2);
        }
    }
    for (const Variable& s : scopes_) {
        Row row;
        row.path = s.name;
        row.variable = s;
        row.scope = true;
        row.expanded = s.reference > 0 && (s.expensive ? expanded_.count(s.name) > 0 : !collapsedScopes_.count(s.name));
        row.loading = row.expanded && !children_.count(s.reference);
        const bool open = row.expanded;
        out.push_back(std::move(row));
        if (open)
            addChildren(s.reference, s.name, 1);
    }
    return out;
}

void Debugs::toggle(const std::string& path)
{
    for (const Row& row : rows()) {
        if (row.path != path || row.variable.reference == 0)
            continue;
        const bool open = !row.expanded;
        if (row.scope && !row.variable.expensive) {
            if (open)
                collapsedScopes_.erase(path);
            else
                collapsedScopes_.insert(path);
        } else if (open) {
            expanded_.insert(path);
        } else {
            expanded_.erase(path);
        }
        if (open && row.variable.reference > 0)
            readVariables(row.variable.reference, path);
        changed();
        return;
    }
}

void Debugs::readWatches()
{
    watchValues_.assign(watches_.size(), {});
    for (std::size_t i = 0; i < watches_.size(); ++i)
        readWatch(i);
}

void Debugs::readWatch(std::size_t index)
{
    if (index >= watches_.size())
        return;
    const std::string expression = watches_[index];
    const int frameId = frame_ >= 0 ? frames_[std::size_t(frame_)].id : -1;
    auto done = [this, index, expression, frameId](const Variable& result, const std::string& error) {
        // Another frame was chosen meanwhile, or the watches changed
        if (frame_ < 0 || frames_[std::size_t(frame_)].id != frameId || index >= watches_.size() || watches_[index] != expression)
            return;
        if (watchValues_.size() < watches_.size())
            watchValues_.resize(watches_.size());
        Variable& value = watchValues_[index];
        value = result;
        value.name = expression;
        if (!error.empty()) {
            value.value = error;
            value.error = true;
            value.reference = 0;
        }
        // What was open at the last stop opens again
        const std::string path = std::string(watchesName) + kSeparator + expression;
        if (value.reference > 0 && expanded_.count(path))
            readVariables(value.reference, path);
        changed();
    };
    evaluate(expression, "watch", done);
}

bool Debugs::evaluate(const std::string& expression, const std::string& context,
                      std::function<void(const Variable& result, const std::string& error)> done)
{
    if (!client_ || state_ != State::Paused || frame_ < 0)
        return false;
    Json args = {{"expression", expression}, {"context", context}, {"frameId", frames_[std::size_t(frame_)].id}};
    client_->request("evaluate", args, then([expression, done](const Json& body) {
                         Variable result = variableOf(body);
                         result.name = expression;
                         done(result, {});
                     }, true),
                     orElse([done](const std::string& why) { done({}, why.empty() ? "Couldn't evaluate it" : why); }, true));
    return true;
}

void Debugs::setValue(const std::string& path, const std::string& value, std::function<void(const std::string& error)> done)
{
    for (const Row& row : rows()) {
        if (row.path != path)
            continue;
        if (!client_ || state_ != State::Paused || row.parent <= 0 || !capabilities_.value("supportsSetVariable", false)) {
            done(adapter_.id + " can't set this value");
            return;
        }
        client_->request("setVariable", {{"variablesReference", row.parent}, {"name", row.variable.name}, {"value", value}},
                         then([this, done](const Json&) {
                             // Others may have changed with it (a reference, a member): read it all again
                             children_.clear();
                             loading_.clear();
                             scopes_.clear();
                             readScopes();
                             readWatches();
                             changed();
                             done({});
                         }, true),
                         orElse([done](const std::string& why) { done(why.empty() ? "The debugger refused the value" : why); }, true));
        return;
    }
    done("It's gone: the program moved on");
}

void Debugs::setWatches(std::vector<std::string> watches)
{
    watches_ = std::move(watches);
    std::erase_if(watches_, [](const std::string& w) { return w.empty(); });
    if (paused())
        readWatches();
    else
        watchValues_.assign(watches_.size(), {});
    changed();
}

void Debugs::addWatch(const std::string& expression)
{
    if (expression.empty())
        return;
    watches_.push_back(expression);
    watchValues_.resize(watches_.size());
    collapsedScopes_.erase(watchesName);
    if (paused())
        readWatch(watches_.size() - 1);
    changed();
}

void Debugs::removeWatch(std::size_t index)
{
    if (index >= watches_.size())
        return;
    watches_.erase(watches_.begin() + std::ptrdiff_t(index));
    if (index < watchValues_.size())
        watchValues_.erase(watchValues_.begin() + std::ptrdiff_t(index));
    changed();
}

void Debugs::editWatch(std::size_t index, const std::string& expression)
{
    if (index >= watches_.size())
        return;
    if (expression.empty()) {
        removeWatch(index);
        return;
    }
    watches_[index] = expression;
    watchValues_.resize(watches_.size());
    watchValues_[index] = {};
    if (paused())
        readWatch(index);
    changed();
}

std::vector<std::pair<std::string, std::string>> Debugs::frameValues() const
{
    std::vector<std::pair<std::string, std::string>> out;
    if (state_ != State::Paused)
        return out;
    for (const Variable& s : scopes_) {
        if (s.expensive)
            continue;
        const auto it = children_.find(s.reference);
        if (it == children_.end())
            continue;
        for (const Variable& v : it->second) {
            if (v.name.empty() || v.value.empty())
                continue;
            std::string value = v.value;
            // gdb shows a reference by its address ("@0x7ffe…"), and one to a plain value as "@0x7ffe…: 5"
            if (value.rfind("@0x", 0) == 0) {
                const std::size_t colon = value.find(": ");
                value = colon == std::string::npos ? std::string() : value.substr(colon + 2);
            }
            if (value.empty() || value == "{...}") {
                // Its members, if they've been read; otherwise that it has some
                value = "{";
                if (const auto members = children_.find(v.reference); v.reference > 0 && members != children_.end()) {
                    for (const Variable& m : members->second)
                        value += (value.size() > 1 ? ", " : "") + m.name + " = " + m.value;
                } else {
                    value += "\u2026";
                }
                value += "}";
            }
            out.emplace_back(v.name, value);
        }
    }
    return out;
}

std::pair<fs::path, int> Debugs::location() const
{
    if (state_ != State::Paused || frame_ < 0 || frame_ >= int(frames_.size()))
        return {};
    return {frames_[std::size_t(frame_)].file, frames_[std::size_t(frame_)].line};
}

void Debugs::step(const char* command)
{
    if (!client_ || state_ != State::Paused)
        return;
    client_->request(command, {{"threadId", thread_}},
                     {}, orElse([this, command](const std::string& why) { line(std::string(command) + ": " + why, "error"); }));
    state_ = State::Running;
    frames_.clear();
    frame_ = -1;
    scopes_.clear();
    if (onLocation)
        onLocation();
    changed();
}

void Debugs::runToCursor(const fs::path& file, int line)
{
    if (!client_ || state_ != State::Paused || file.empty() || line < 0)
        return;
    // A breakpoint of the project's own there stops it anyway
    const LineBreakpoint* b = breakpoints_.find(file, line);
    if (!b || !b->enabled) {
        if (cursorSet_ && cursorFile_ != file)
            sendBreakpoints(cursorFile_); // an earlier one's file, without it
        cursorSet_ = true;
        cursorFile_ = file;
        cursorLine_ = line;
        cursorId_ = -1;
        sendBreakpoints(file);
    }
    step("continue");
}

bool Debugs::setNextStatement(const fs::path& file, int line, std::string& why)
{
    if (!client_ || state_ != State::Paused || frames_.empty()) {
        why = "The program isn't paused";
        return false;
    }
    if (frame_ != 0) {
        why = "Set Next Statement moves the top frame, and the frame chosen is a caller's. Choose the top one first.";
        return false;
    }
    const Frame& top = frames_.front();
    if (top.file.empty() || top.file != file) {
        why = top.file.empty() ? "The top frame has no source." :
                                 "Set Next Statement stays in the function that's running, in " + top.file.filename().string() + ".";
        return false;
    }
    const int thread = thread_;
    if (capabilities_.value("supportsGotoTargetsRequest", false)) {
        client_->request("gotoTargets", {{"source", {{"path", file.string()}}}, {"line", line + 1}},
                         then([this, thread](const Json& body) {
                             const Json targets = body.value("targets", Json::array());
                             if (!targets.is_array() || targets.empty()) {
                                 if (onMessage)
                                     onMessage("There's no code on that line to go to");
                                 return;
                             }
                             client_->request("goto", {{"threadId", thread}, {"targetId", number(targets[0], "id")}}, {},
                                              orElse([this](const std::string& why) {
                                                  if (onMessage)
                                                      onMessage("Couldn't set the next statement: " + why);
                                              }));
                         }, true),
                         orElse([this](const std::string& why) {
                             if (onMessage)
                                 onMessage("Couldn't set the next statement: " + why);
                         }, true));
        return true;
    }
    if (adapter_.kind != DebugAdapter::Kind::Gdb) {
        why = adapter_.id + " can't move the execution point (it has no goto)";
        return false;
    }
    // gdb's DAP mode has no goto: a temporary breakpoint where it goes, and a jump there, in the top frame
    const std::string location = gdbLocation(file, line);
    const Json frameId = top.id;
    client_->request("evaluate", {{"expression", "tbreak " + location}, {"context", "repl"}, {"frameId", frameId}}, {},
                     orElse([this](const std::string& why) {
                         if (onMessage)
                             onMessage("Couldn't set the next statement: " + why);
                     }));
    jumping_ = true;
    client_->request("evaluate", {{"expression", "jump " + location}, {"context", "repl"}, {"frameId", frameId}}, {},
                     orElse([this](const std::string& why) {
                         jumping_ = false;
                         if (onMessage)
                             onMessage("Couldn't set the next statement: " + why);
                     }));
    return true;
}

void Debugs::resume() { step("continue"); }
void Debugs::stepOver() { step("next"); }
void Debugs::stepInto() { step("stepIn"); }
void Debugs::stepOut() { step("stepOut"); }

void Debugs::pause()
{
    if (!client_ || state_ != State::Running)
        return;
    int thread = thread_;
    if (thread == 0 && !threads_.empty())
        thread = threads_.front().id;
    client_->request("pause", {{"threadId", thread == 0 ? 1 : thread}});
}

void Debugs::evaluate(const std::string& expression)
{
    line(expression, "echo");
    if (!client_ || (state_ != State::Paused && state_ != State::Running)) {
        line("Nothing is being debugged.", "error");
        return;
    }
    Json args = {{"expression", expression}, {"context", "repl"}};
    if (state_ == State::Paused && frame_ >= 0)
        args["frameId"] = frames_[std::size_t(frame_)].id;
    client_->request("evaluate", args, then([this](const Json& body) {
                         std::string result = text(body, "result");
                         while (!result.empty() && result.back() == '\n')
                             result.pop_back();
                         for (std::size_t start = 0; !result.empty();) {
                             const std::size_t end = result.find('\n', start);
                             line(result.substr(start, end == std::string::npos ? std::string::npos : end - start));
                             if (end == std::string::npos)
                                 break;
                             start = end + 1;
                         }
                     }),
                     orElse([this](const std::string& why) { line(why, "error"); }));
}

void Debugs::stop()
{
    if (state_ == State::Building) {
        builds_.stop();
        line("Stopped.", "note");
        ++sessions_;
        state_ = State::Exited;
        changed();
        return;
    }
    if (client_)
        ended(attached_ ? "Detached from " + current_ + ". It goes on running." : "Stopped.", true);
}

void Debugs::ended(const std::string& why, bool note)
{
    if (!partial_.empty()) {
        std::string rest;
        rest.swap(partial_);
        line(rest);
    }
    if (client_) {
        dying_ = std::move(client_);
        if (dying_->running()) {
            // Ask it to end the program and itself; it goes once it answers, or with the next session
            const std::weak_ptr<char> alive = alive_;
            DapClient* dying = dying_.get();
            auto gone = [this, alive, dying] {
                app_.post([this, alive, dying] {
                    if (!alive.expired() && dying_.get() == dying)
                        dying_.reset();
                });
            };
            // A process attached to goes on running
            dying_->request("disconnect", {{"terminateDebuggee", !attached_}}, [gone](const Json&) { gone(); },
                            [gone](const std::string&) { gone(); });
        }
    }
    ++generation_;
    const bool wasRunning = state_ != State::Failed;
    state_ = State::Exited;
    threads_.clear();
    frames_.clear();
    frame_ = -1;
    scopes_.clear();
    children_.clear();
    loading_.clear();
    breakpointIds_.clear();
    functionIds_.clear();
    exceptionIds_.clear();
    cursorSet_ = false;
    cursorId_ = -1;
    jumping_ = false;
    attaching_ = false;
    breakpoints_.clearVerified();
    ++sessions_;
    if (!why.empty())
        line(why, note ? "note" : "error");
    if (wasRunning && haveExitCode_) {
        line("");
        line("Process finished with exit code " + std::to_string(exitCode_), exitCode_ == 0 ? "note" : "error");
    }
    if (onLocation)
        onLocation();
    if (onBreakpoints)
        onBreakpoints();
    changed();
}

void Debugs::reset()
{
    if (state_ == State::Building)
        builds_.stop();
    if (client_)
        ended("");
    dying_.reset();
    state_ = State::Idle;
    current_.clear();
    console_.clear();
    expanded_.clear();
    collapsedScopes_.clear();
    if (onStart)
        onStart();
    changed();
}

} // namespace cm
