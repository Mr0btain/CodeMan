#include "ext/WasmHost.hpp"

#include <wasi.h>
#include <wasmtime.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace cm {

namespace {

using Clock = std::chrono::steady_clock;

/** How often the engine's epoch ticks while a call runs: the resolution of the time limit and of stop() */
constexpr std::chrono::milliseconds tick{10};

/** The interface the host API is imported as (sdk/wit/extension.wit) */
constexpr std::string_view hostInterface = "codeman:extension/host@0.1.0";

std::string text(const wasm_name_t& name)
{
    return std::string(name.data, name.size);
}

std::string takeMessage(wasmtime_error_t* error)
{
    wasm_name_t message;
    wasmtime_error_message(error, &message);
    std::string out = text(message);
    wasm_byte_vec_delete(&message);
    wasmtime_error_delete(error);
    return out;
}

/**
 * The cause of a trap, without the backtrace: wasmtime's message is "error while executing at wasm backtrace: ...
 * Caused by: 0: ... 1: wasm trap: out of bounds memory access"; the last line says what happened
 */
std::string shortMessage(const std::string& message)
{
    const std::size_t caused = message.find("Caused by:");
    if (caused == std::string::npos)
        return message.substr(0, message.find('\n'));
    std::string last;
    std::size_t start = caused + 10;
    while (start < message.size()) {
        std::size_t end = message.find('\n', start);
        if (end == std::string::npos)
            end = message.size();
        std::string line = message.substr(start, end - start);
        line.erase(0, line.find_first_not_of(" \t"));
        // "1: wasm trap: ..." loses its number
        if (const std::size_t colon = line.find(": "); colon != std::string::npos && colon > 0 &&
            std::all_of(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(colon), ::isdigit))
            line.erase(0, colon + 2);
        if (!line.empty())
            last = line;
        start = end + 1;
    }
    return last.empty() ? message.substr(0, message.find('\n')) : last;
}

wasmtime_component_val_t stringVal(const std::string& s)
{
    wasmtime_component_val_t v{};
    v.kind = WASMTIME_COMPONENT_STRING;
    wasm_name_new(&v.of.string, s.size(), s.data());
    return v;
}

/** result<_, string>: ok, or an error with [error] */
void setResult(wasmtime_component_val_t& out, const std::optional<std::string>& error)
{
    out.kind = WASMTIME_COMPONENT_RESULT;
    out.of.result.is_ok = !error;
    out.of.result.val = nullptr;
    if (error) {
        wasmtime_component_val_t message = stringVal(*error);
        out.of.result.val = wasmtime_component_val_new(&message);
    }
}

} // namespace

struct Extension;

struct ExtensionHost::Impl {
    ExtensionServices services;
    ExtensionLimits limits;
    wasm_engine_t* engine = nullptr;
    wasmtime_component_linker_t* linker = nullptr;
    std::mutex linkerMutex;
    /** False once the host is being destroyed: posted tasks then do nothing */
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

    // The epoch ticks only while a call runs
    std::thread ticker;
    std::mutex tickMutex;
    std::condition_variable tickWake;
    int activeCalls = 0;
    bool tickQuit = false;

    mutable std::mutex mutex;
    std::vector<std::shared_ptr<Extension>> extensions;

    /** Runs [task] on the UI thread, unless the host is gone by then */
    void toUi(std::function<void()> task)
    {
        if (!services.post)
            return;
        services.post([alive = alive, task = std::move(task)] {
            if (*alive)
                task();
        });
    }

    void callStarted()
    {
        {
            std::lock_guard lock(tickMutex);
            ++activeCalls;
        }
        tickWake.notify_all();
    }
    void callEnded()
    {
        std::lock_guard lock(tickMutex);
        --activeCalls;
    }
    void tickLoop()
    {
        std::unique_lock lock(tickMutex);
        while (!tickQuit) {
            tickWake.wait(lock, [this] { return tickQuit || activeCalls > 0; });
            while (!tickQuit && activeCalls > 0) {
                lock.unlock();
                std::this_thread::sleep_for(tick);
                wasmtime_engine_increment_epoch(engine);
                lock.lock();
            }
        }
    }

    void stopExtension(const std::shared_ptr<Extension>& ext);
};

/** One loaded extension: its thread, its queue of calls, and (on its thread only) its wasm store */
struct Extension {
    std::string id;
    ExtensionHost::Impl* host = nullptr;
    std::thread thread;

    std::mutex mutex;
    /** Wakes its thread for a job or to quit, and wakes it from waiting for the UI */
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool quit = false;
    std::atomic<bool> stopping{false};
    std::atomic<ExtensionHost::State> state{ExtensionHost::State::Starting};

    // Its thread only
    wasmtime_component_t* component = nullptr;
    wasmtime_store_t* store = nullptr;
    wasmtime_component_instance_t instance{};
    wasmtime_component_func_t activate{};
    wasmtime_component_func_t runCommand{};
    bool hasRunCommand = false;
    /** When the call in progress started, moved on by time spent waiting for the UI */
    Clock::time_point callStart;
    /** Why the call in progress was interrupted, when it was the host that did it */
    std::string interrupted;
    /** Log lines from the call in progress, for the flood limit. Its output comes from other threads, so atomic */
    std::atomic<int> linesThisCall{0};

    // What it wrote to stdout and stderr, short of a line end. wasmtime's WASI writes them from its own worker
    // threads, so they're guarded
    std::mutex outputMutex;
    std::string stdoutLine;
    std::string stderrLine;

    wasmtime_context_t* context() const { return wasmtime_store_context(store); }

    void log(ExtensionLevel level, const std::string& message)
    {
        const int line = ++linesThisCall;
        if (line > host->limits.logLinesPerCall) {
            if (line == host->limits.logLinesPerCall + 1)
                host->toUi([host = host, id = id] {
                    if (host->services.log)
                        host->services.log(id, ExtensionLevel::Warning, "(more lines from this call were dropped)");
                });
            return;
        }
        host->toUi([host = host, id = id, level, message] {
            if (host->services.log)
                host->services.log(id, level, message);
        });
    }

    /** Output from stdout or stderr: whole lines go to the log. Any thread */
    void output(bool err, const unsigned char* data, std::size_t size)
    {
        std::vector<std::string> lines;
        {
            std::lock_guard lock(outputMutex);
            std::string& line = err ? stderrLine : stdoutLine;
            line.append(reinterpret_cast<const char*>(data), size);
            std::size_t newline;
            while ((newline = line.find('\n')) != std::string::npos) {
                std::string whole = line.substr(0, newline);
                if (!whole.empty() && whole.back() == '\r')
                    whole.pop_back();
                lines.push_back(std::move(whole));
                line.erase(0, newline + 1);
            }
        }
        for (const std::string& line : lines)
            log(err ? ExtensionLevel::Warning : ExtensionLevel::Info, line);
    }
    /** What's left of a line at the end of a call */
    void flushOutput()
    {
        std::string out, err;
        {
            std::lock_guard lock(outputMutex);
            out = std::exchange(stdoutLine, {});
            err = std::exchange(stderrLine, {});
        }
        if (!out.empty())
            log(ExtensionLevel::Info, out);
        if (!err.empty())
            log(ExtensionLevel::Warning, err);
    }

    /**
     * Runs [ask] on the UI thread and waits for its answer. Nullopt if the extension is stopped meanwhile. The wait
     * doesn't count toward the call's time limit
     */
    template <typename T>
    std::optional<T> askUi(std::function<T()> ask)
    {
        struct Answer {
            bool done = false;
            T value{};
        };
        auto answer = std::make_shared<Answer>();
        const Clock::time_point asked = Clock::now();
        // The posted task keeps the extension alive until it has answered
        host->toUi([self = selfRef.lock(), answer, ask = std::move(ask)] {
            if (!self)
                return;
            T value = ask();
            {
                std::lock_guard lock(self->mutex);
                answer->done = true;
                answer->value = std::move(value);
            }
            self->wake.notify_all();
        });
        std::unique_lock lock(mutex);
        wake.wait(lock, [&] { return answer->done || stopping.load(); });
        callStart += Clock::now() - asked;
        if (!answer->done)
            return std::nullopt;
        return answer->value;
    }

    std::weak_ptr<Extension> selfRef;
};

namespace {

Extension* extensionOf(wasmtime_context_t* context)
{
    return static_cast<Extension*>(wasmtime_context_get_data(context));
}

ExtensionLevel levelOf(const wasmtime_component_val_t& v)
{
    if (v.kind == WASMTIME_COMPONENT_ENUM) {
        const std::string name = text(v.of.enumeration);
        if (name == "warning")
            return ExtensionLevel::Warning;
        if (name == "error")
            return ExtensionLevel::Error;
    }
    return ExtensionLevel::Info;
}

/** Checks a host function's arguments are [kinds]; an error to trap with if not */
wasmtime_error_t* expect(const wasmtime_component_val_t* args, std::size_t count,
                         std::initializer_list<wasmtime_component_valkind_t> kinds, std::size_t results,
                         std::size_t wantResults, const char* name)
{
    bool ok = count == kinds.size() && results == wantResults;
    std::size_t i = 0;
    for (auto kind : kinds)
        ok = ok && i < count && args[i++].kind == kind;
    if (ok)
        return nullptr;
    return wasmtime_error_new((std::string("codeman host: ") + name + " called with the wrong arguments").c_str());
}

wasmtime_error_t* hostLog(void*, wasmtime_context_t* context, const wasmtime_component_func_type_t*,
                          wasmtime_component_val_t* args, std::size_t count, wasmtime_component_val_t*,
                          std::size_t results)
{
    if (wasmtime_error_t* bad = expect(args, count, {WASMTIME_COMPONENT_ENUM, WASMTIME_COMPONENT_STRING}, results, 0, "log"))
        return bad;
    extensionOf(context)->log(levelOf(args[0]), text(args[1].of.string));
    return nullptr;
}

wasmtime_error_t* hostShowMessage(void*, wasmtime_context_t* context, const wasmtime_component_func_type_t*,
                                  wasmtime_component_val_t* args, std::size_t count, wasmtime_component_val_t*,
                                  std::size_t results)
{
    if (wasmtime_error_t* bad =
            expect(args, count, {WASMTIME_COMPONENT_ENUM, WASMTIME_COMPONENT_STRING}, results, 0, "show-message"))
        return bad;
    Extension* ext = extensionOf(context);
    ext->host->toUi([host = ext->host, id = ext->id, level = levelOf(args[0]), message = text(args[1].of.string)] {
        if (host->services.showMessage)
            host->services.showMessage(id, level, message);
    });
    return nullptr;
}

wasmtime_error_t* hostRegisterCommand(void*, wasmtime_context_t* context, const wasmtime_component_func_type_t*,
                                      wasmtime_component_val_t* args, std::size_t count,
                                      wasmtime_component_val_t* out, std::size_t results)
{
    if (wasmtime_error_t* bad = expect(args, count, {WASMTIME_COMPONENT_STRING, WASMTIME_COMPONENT_STRING}, results,
                                       1, "register-command"))
        return bad;
    Extension* ext = extensionOf(context);
    const std::string id = text(args[0].of.string);
    const std::string title = text(args[1].of.string);
    const std::string prefix = ext->id + ".";
    if (id.size() <= prefix.size() || id.compare(0, prefix.size(), prefix) != 0) {
        setResult(out[0], "a command's id must start with \"" + prefix + "\": " + id);
        return nullptr;
    }
    if (title.empty()) {
        setResult(out[0], "command " + id + " needs a title");
        return nullptr;
    }
    ext->host->toUi([host = ext->host, ext = ext->id, id, title] {
        if (host->services.registerCommand)
            host->services.registerCommand(ext, id, title);
    });
    setResult(out[0], std::nullopt);
    return nullptr;
}

wasmtime_error_t* hostExecuteCommand(void*, wasmtime_context_t* context, const wasmtime_component_func_type_t*,
                                     wasmtime_component_val_t* args, std::size_t count,
                                     wasmtime_component_val_t* out, std::size_t results)
{
    if (wasmtime_error_t* bad = expect(args, count, {WASMTIME_COMPONENT_STRING}, results, 1, "execute-command"))
        return bad;
    Extension* ext = extensionOf(context);
    const std::optional<bool> ran =
        ext->askUi<bool>([host = ext->host, ext = ext->id, command = text(args[0].of.string)] {
            return host->services.executeCommand && host->services.executeCommand(ext, command);
        });
    if (!ran)
        return wasmtime_error_new("the extension was stopped");
    out[0].kind = WASMTIME_COMPONENT_BOOL;
    out[0].of.boolean = *ran;
    return nullptr;
}

wasmtime_error_t* onDeadline(wasmtime_context_t* context, void*, std::uint64_t* delta,
                             wasmtime_update_deadline_kind_t* kind)
{
    Extension* ext = extensionOf(context);
    if (ext->stopping) {
        ext->interrupted = "stopped";
        return wasmtime_error_new("stopped");
    }
    const auto limit = ext->host->limits.callTime;
    if (Clock::now() - ext->callStart > limit) {
        const double seconds = std::chrono::duration<double>(limit).count();
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "a call ran longer than %g s", seconds);
        ext->interrupted = buffer;
        return wasmtime_error_new(buffer);
    }
    *delta = 1;
    *kind = WASMTIME_UPDATE_DEADLINE_CONTINUE;
    return nullptr;
}

// stdout and stderr, on wasmtime's threads. [data] is a shared_ptr<Extension> each stream owns: a write can come late
std::ptrdiff_t onStdout(void* data, const unsigned char* bytes, std::size_t size)
{
    (*static_cast<std::shared_ptr<Extension>*>(data))->output(false, bytes, size);
    return static_cast<std::ptrdiff_t>(size);
}

std::ptrdiff_t onStderr(void* data, const unsigned char* bytes, std::size_t size)
{
    (*static_cast<std::shared_ptr<Extension>*>(data))->output(true, bytes, size);
    return static_cast<std::ptrdiff_t>(size);
}

void releaseStream(void* data)
{
    delete static_cast<std::shared_ptr<Extension>*>(data);
}

/** Why a call failed, for the user: the host's own reason if it interrupted it, else the trap's cause */
std::string failure(Extension& ext, const std::string& message)
{
    return !ext.interrupted.empty() ? ext.interrupted : shortMessage(message);
}

void report(ExtensionHost::Impl* host, const std::string& id, const std::string& why)
{
    host->toUi([host, id, why] {
        if (host->services.stopped)
            host->services.stopped(id, why);
    });
}

/**
 * Calls [fn], which returns result<_, string>. Nullopt if it returned ok; else the error it returned. A trap (or an
 * interruption) sets [trapped] with why: the instance can't be entered again
 */
std::optional<std::string> callExport(Extension& ext, wasmtime_component_func_t& fn,
                                      std::vector<wasmtime_component_val_t> args, std::string& trapped)
{
    ext.callStart = Clock::now();
    ext.interrupted.clear();
    ext.linesThisCall = 0;
    wasmtime_context_set_epoch_deadline(ext.context(), 1);
    ext.host->callStarted();
    wasmtime_component_val_t result{};
    wasmtime_error_t* error = wasmtime_component_func_call(&fn, ext.context(), args.data(), args.size(), &result, 1);
    ext.host->callEnded();
    ext.flushOutput();
    for (wasmtime_component_val_t& arg : args)
        wasmtime_component_val_delete(&arg);
    if (error) {
        const std::string message = takeMessage(error);
        trapped = failure(ext, message);
        if (trapped != message)
            ext.log(ExtensionLevel::Error, message);
        return trapped;
    }
    std::optional<std::string> returned;
    if (result.kind == WASMTIME_COMPONENT_RESULT && !result.of.result.is_ok) {
        const wasmtime_component_val_t* v = result.of.result.val;
        returned = v && v->kind == WASMTIME_COMPONENT_STRING ? text(v->of.string) : std::string("failed");
    }
    wasmtime_component_val_delete(&result);
    return returned;
}

/** The export [name] of the instance, if it has one */
bool exportedFunc(Extension& ext, std::string_view name, wasmtime_component_func_t& out)
{
    wasmtime_component_export_index_t* index = wasmtime_component_instance_get_export_index(
        &ext.instance, ext.context(), nullptr, name.data(), name.size());
    if (!index)
        return false;
    const bool found = wasmtime_component_instance_get_func(&ext.instance, ext.context(), index, &out);
    wasmtime_component_export_index_delete(index);
    return found;
}

/** Compiles, instantiates and activates; the reason if it can't */
std::optional<std::string> load(Extension& ext, const std::string& bytes)
{
    ExtensionHost::Impl& host = *ext.host;
    if (wasmtime_error_t* error = wasmtime_component_new(
            host.engine, reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &ext.component)) {
        const std::string message = takeMessage(error);
        ext.log(ExtensionLevel::Error, message);
        return "not a WebAssembly component CodeMan can load (" + shortMessage(message) + ")";
    }
    ext.store = wasmtime_store_new(host.engine, &ext, nullptr);
    const auto memory = static_cast<std::int64_t>(host.limits.memoryBytes);
    wasmtime_store_limiter(ext.store, memory, -1, -1, -1, -1);
    wasmtime_store_epoch_deadline_callback(ext.store, onDeadline, nullptr, nullptr);
    // WASI with nothing in it: no files, no network, no environment. Its output goes to the extension's log
    wasi_config_t* wasi = wasi_config_new();
    wasi_config_set_stdout_custom(wasi, onStdout, new std::shared_ptr<Extension>(ext.selfRef), releaseStream);
    wasi_config_set_stderr_custom(wasi, onStderr, new std::shared_ptr<Extension>(ext.selfRef), releaseStream);
    if (wasmtime_error_t* error = wasmtime_context_set_wasi(ext.context(), wasi))
        return "couldn't set up its sandbox (" + takeMessage(error) + ")";

    // Instantiating runs its start functions (static constructors): limited like a call
    ext.callStart = Clock::now();
    wasmtime_context_set_epoch_deadline(ext.context(), 1);
    host.callStarted();
    wasmtime_error_t* error;
    {
        std::lock_guard lock(host.linkerMutex);
        error = wasmtime_component_linker_instantiate(host.linker, ext.context(), ext.component, &ext.instance);
    }
    host.callEnded();
    ext.flushOutput();
    if (error) {
        const std::string message = takeMessage(error);
        ext.log(ExtensionLevel::Error, message);
        if (!ext.interrupted.empty())
            return ext.interrupted;
        // A missing import is the usual case: built for a newer CodeMan, or using WASI it doesn't give
        if (message.find("import") != std::string::npos)
            return "it needs something this CodeMan doesn't have (" + message.substr(0, message.find('\n')) + ")";
        return shortMessage(message);
    }
    if (!exportedFunc(ext, "activate", ext.activate))
        return "it isn't a CodeMan extension (it has no activate)";
    ext.hasRunCommand = exportedFunc(ext, "run-command", ext.runCommand);

    std::string trapped;
    if (std::optional<std::string> failed = callExport(ext, ext.activate, {}, trapped))
        return "activate failed: " + *failed;
    return std::nullopt;
}

void threadMain(const std::shared_ptr<Extension>& ext, std::string bytes)
{
    ExtensionHost::Impl* host = ext->host;
    std::optional<std::string> failed = load(*ext, bytes);
    bytes = {};
    if (failed) {
        ext->state = ExtensionHost::State::Stopped;
        report(host, ext->id, ext->stopping ? std::string() : *failed);
    } else {
        ext->state = ExtensionHost::State::Running;
        host->toUi([host, id = ext->id] {
            if (host->services.started)
                host->services.started(id);
        });
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lock(ext->mutex);
                ext->wake.wait(lock, [&] { return ext->quit || !ext->jobs.empty(); });
                if (ext->quit)
                    break;
                job = std::move(ext->jobs.front());
                ext->jobs.pop_front();
            }
            job();
            if (ext->state == ExtensionHost::State::Stopped)
                break;
        }
        if (ext->state != ExtensionHost::State::Stopped) {
            ext->state = ExtensionHost::State::Stopped;
            report(host, ext->id, {});
        }
    }
    if (ext->store)
        wasmtime_store_delete(ext->store);
    if (ext->component)
        wasmtime_component_delete(ext->component);
    ext->store = nullptr;
    ext->component = nullptr;
}

} // namespace

void ExtensionHost::Impl::stopExtension(const std::shared_ptr<Extension>& ext)
{
    ext->stopping = true;
    {
        std::lock_guard lock(ext->mutex);
        ext->quit = true;
    }
    ext->wake.notify_all();
    if (ext->thread.joinable())
        ext->thread.join();
}

bool ExtensionHost::available()
{
    return true;
}

std::string ExtensionHost::runtimeVersion()
{
    return WASMTIME_VERSION;
}

ExtensionHost::ExtensionHost(ExtensionServices services, ExtensionLimits limits) : impl_(std::make_shared<Impl>())
{
    impl_->services = std::move(services);
    impl_->limits = limits;
    wasm_config_t* config = wasm_config_new();
    wasmtime_config_epoch_interruption_set(config, true);
    impl_->engine = wasm_engine_new_with_config(config);
    impl_->linker = wasmtime_component_linker_new(impl_->engine);
    if (wasmtime_error_t* error = wasmtime_component_linker_add_wasip2(impl_->linker))
        takeMessage(error);
    wasmtime_component_linker_instance_t* root = wasmtime_component_linker_root(impl_->linker);
    wasmtime_component_linker_instance_t* host = nullptr;
    if (wasmtime_error_t* error = wasmtime_component_linker_instance_add_instance(root, hostInterface.data(),
                                                                                  hostInterface.size(), &host))
        takeMessage(error);
    if (host) {
        auto add = [host](std::string_view name, wasmtime_component_func_callback_t fn) {
            if (wasmtime_error_t* error =
                    wasmtime_component_linker_instance_add_func(host, name.data(), name.size(), fn, nullptr, nullptr))
                takeMessage(error);
        };
        add("log", hostLog);
        add("show-message", hostShowMessage);
        add("register-command", hostRegisterCommand);
        add("execute-command", hostExecuteCommand);
        wasmtime_component_linker_instance_delete(host);
    }
    wasmtime_component_linker_instance_delete(root);
    impl_->ticker = std::thread([impl = impl_.get()] { impl->tickLoop(); });
}

ExtensionHost::~ExtensionHost()
{
    *impl_->alive = false;
    std::vector<std::shared_ptr<Extension>> all;
    {
        std::lock_guard lock(impl_->mutex);
        all = impl_->extensions;
    }
    // Ask them all first, so they wind down together
    for (const auto& ext : all) {
        ext->stopping = true;
        {
            std::lock_guard lock(ext->mutex);
            ext->quit = true;
        }
        ext->wake.notify_all();
    }
    for (const auto& ext : all)
        impl_->stopExtension(ext);
    {
        std::lock_guard lock(impl_->tickMutex);
        impl_->tickQuit = true;
    }
    impl_->tickWake.notify_all();
    impl_->ticker.join();
    wasmtime_component_linker_delete(impl_->linker);
    wasm_engine_delete(impl_->engine);
}

void ExtensionHost::start(const std::string& id, std::string component)
{
    stop(id);
    auto ext = std::make_shared<Extension>();
    ext->id = id;
    ext->host = impl_.get();
    ext->selfRef = ext;
    {
        std::lock_guard lock(impl_->mutex);
        auto& list = impl_->extensions;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const auto& e) { return e->id == id; }), list.end());
        list.push_back(ext);
    }
    ext->thread = std::thread(threadMain, ext, std::move(component));
}

void ExtensionHost::runCommand(const std::string& id, const std::string& command)
{
    std::shared_ptr<Extension> ext;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& e : impl_->extensions)
            if (e->id == id)
                ext = e;
    }
    if (!ext)
        return;
    {
        std::lock_guard lock(ext->mutex);
        if (ext->quit)
            return;
        ext->jobs.push_back([raw = ext.get(), command] {
            Extension& e = *raw;
            if (e.state != State::Running || !e.hasRunCommand)
                return;
            std::string trapped;
            std::optional<std::string> failed = callExport(e, e.runCommand, {stringVal(command)}, trapped);
            if (!trapped.empty()) {
                e.state = State::Stopped;
                report(e.host, e.id, e.stopping ? std::string() : trapped);
            } else if (failed) {
                e.host->toUi([host = e.host, id = e.id, message = *failed] {
                    if (host->services.showMessage)
                        host->services.showMessage(id, ExtensionLevel::Error, message);
                });
            }
        });
    }
    ext->wake.notify_all();
}

void ExtensionHost::stop(const std::string& id)
{
    std::shared_ptr<Extension> ext;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& e : impl_->extensions)
            if (e->id == id)
                ext = e;
    }
    if (ext)
        impl_->stopExtension(ext);
}

ExtensionHost::State ExtensionHost::state(const std::string& id) const
{
    std::lock_guard lock(impl_->mutex);
    for (const auto& e : impl_->extensions)
        if (e->id == id)
            return e->state;
    return State::Stopped;
}

std::vector<std::string> ExtensionHost::extensions() const
{
    std::lock_guard lock(impl_->mutex);
    std::vector<std::string> ids;
    for (const auto& e : impl_->extensions)
        ids.push_back(e->id);
    return ids;
}

} // namespace cm
