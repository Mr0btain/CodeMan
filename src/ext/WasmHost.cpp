#include "ext/WasmHost.hpp"

#include "core/Process.hpp"
#include "ext/PanelMarkup.hpp"

#include <nlohmann/json.hpp>

#include <wasi.h>
#include <wasmtime.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

namespace cm {

namespace {

using Clock = std::chrono::steady_clock;
using Val = wasmtime_component_val_t;

/** How often the engine's epoch ticks while a call runs: the resolution of the time limit and of stop() */
constexpr std::chrono::milliseconds tick{10};

/** The interfaces the API is imported as (sdk/wit/extension.wit) */
constexpr std::string_view typesInterface = "codeman:extension/types@0.1.0";
constexpr std::string_view hostInterface = "codeman:extension/host@0.1.0";
constexpr std::string_view workspaceInterface = "codeman:extension/workspace@0.1.0";
constexpr std::string_view windowInterface = "codeman:extension/window@0.1.0";
constexpr std::string_view processInterface = "codeman:extension/process@0.1.0";
constexpr std::string_view networkInterface = "codeman:extension/network@0.1.0";
constexpr std::string_view debugInterface = "codeman:extension/servers@0.1.0";
constexpr std::size_t maxPanelData = 4u << 20;

// How much of an extension's text reaches the UI: more is cut, with "…"
constexpr std::size_t maxMessage = 8 * 1024;
constexpr std::size_t maxTitle = 200;
/** A line of stdout or stderr that long without a line end goes to the log as it is */
constexpr std::size_t maxPendingLine = 8 * 1024;
/** Items in one quick pick */
constexpr std::size_t maxPickItems = 10'000;

std::string text(const wasm_name_t& name)
{
    return std::string(name.data, name.size);
}

/** [s] cut to [max] bytes (and not mid character), with "…" if it was */
std::string clip(std::string s, std::size_t max)
{
    if (s.size() <= max)
        return s;
    std::size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80)
        --end;
    s.resize(end);
    return s + "…";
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

// --- Component values: made here, given to wasmtime, which frees them ---

Val stringVal(const std::string& s)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_STRING;
    wasm_name_new(&v.of.string, s.size(), s.data());
    return v;
}

Val u32Val(std::uint32_t n)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_U32;
    v.of.u32 = n;
    return v;
}

Val boolVal(bool b)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_BOOL;
    v.of.boolean = b;
    return v;
}

Val recordVal(std::vector<std::pair<const char*, Val>> fields)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_RECORD;
    wasmtime_component_valrecord_new_uninit(&v.of.record, fields.size());
    for (std::size_t i = 0; i < fields.size(); ++i) {
        wasm_name_new_from_string(&v.of.record.data[i].name, fields[i].first);
        v.of.record.data[i].val = fields[i].second;
    }
    return v;
}

Val listVal(std::vector<Val> items)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_LIST;
    wasmtime_component_vallist_new_uninit(&v.of.list, items.size());
    for (std::size_t i = 0; i < items.size(); ++i)
        v.of.list.data[i] = items[i];
    return v;
}

Val optionVal(std::optional<Val> inner)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_OPTION;
    v.of.option = inner ? wasmtime_component_val_new(&*inner) : nullptr;
    return v;
}

/** result<T, string>: ok with [ok] (none for result<_, string>), or an error */
Val okVal(std::optional<Val> ok = std::nullopt)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_RESULT;
    v.of.result.is_ok = true;
    v.of.result.val = ok ? wasmtime_component_val_new(&*ok) : nullptr;
    return v;
}

Val errVal(const std::string& error)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_RESULT;
    v.of.result.is_ok = false;
    Val message = stringVal(error);
    v.of.result.val = wasmtime_component_val_new(&message);
    return v;
}

Val positionVal(const ExtensionPosition& p)
{
    return recordVal({{"line", u32Val(p.line)}, {"column", u32Val(p.column)}});
}

// --- Reading what an extension passed: a wrong shape throws, and traps the extension ---

struct BadArguments {};

const Val& need(const Val& v, wasmtime_component_valkind_t kind)
{
    if (v.kind != kind)
        throw BadArguments{};
    return v;
}

std::string stringOf(const Val& v)
{
    return text(need(v, WASMTIME_COMPONENT_STRING).of.string);
}

std::uint32_t u32Of(const Val& v)
{
    return need(v, WASMTIME_COMPONENT_U32).of.u32;
}

const Val& field(const Val& record, std::string_view name)
{
    need(record, WASMTIME_COMPONENT_RECORD);
    for (std::size_t i = 0; i < record.of.record.size; ++i)
        if (std::string_view(record.of.record.data[i].name.data, record.of.record.data[i].name.size) == name)
            return record.of.record.data[i].val;
    throw BadArguments{};
}

ExtensionPosition positionOf(const Val& v)
{
    return {u32Of(field(v, "line")), u32Of(field(v, "column"))};
}

ExtensionLevel levelOf(const Val& v)
{
    const std::string name = text(need(v, WASMTIME_COMPONENT_ENUM).of.enumeration);
    if (name == "warning")
        return ExtensionLevel::Warning;
    if (name == "error")
        return ExtensionLevel::Error;
    return ExtensionLevel::Info;
}

/** Bits of event-kinds, in the WIT's order */
enum EventBits : std::uint32_t {
    OpenedBit = 1,
    SavedBit = 2,
    ChangedBit = 4,
    ClosedBit = 8,
    ProjectBit = 16,
};

std::uint32_t eventBit(ExtensionEvent::Kind kind)
{
    switch (kind) {
    case ExtensionEvent::Kind::Opened: return OpenedBit;
    case ExtensionEvent::Kind::Saved: return SavedBit;
    case ExtensionEvent::Kind::Changed: return ChangedBit;
    case ExtensionEvent::Kind::Closed: return ClosedBit;
    case ExtensionEvent::Kind::ProjectOpened:
    case ExtensionEvent::Kind::ProjectClosed: return ProjectBit;
    }
    return 0;
}

Val eventVal(const ExtensionEvent& e)
{
    static const char* const names[] = {"opened", "saved", "changed", "closed", "project-opened", "project-closed"};
    Val v{};
    v.kind = WASMTIME_COMPONENT_VARIANT;
    wasm_name_new_from_string(&v.of.variant.discriminant, names[static_cast<int>(e.kind)]);
    if (e.kind == ExtensionEvent::Kind::ProjectClosed) {
        v.of.variant.val = nullptr;
    } else {
        Val path = stringVal(e.path);
        v.of.variant.val = wasmtime_component_val_new(&path);
    }
    return v;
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
    std::shared_ptr<Extension> find(const std::string& id) const;
};

/** One loaded extension: its thread, its queue of calls, and (on its thread only) its wasm store */
struct Extension {
    std::string id;
    ExtensionHost::Impl* host = nullptr;
    std::thread thread;
    std::weak_ptr<Extension> selfRef;

    std::mutex mutex;
    /** Wakes its thread for a job or to quit, and wakes it from waiting for the UI */
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool quit = false;
    /** Documents with a Changed event queued, so a busy extension isn't sent one per keystroke */
    std::set<std::string> changedQueued;
    /** Panel events queued that the next of the same replaces (a field's typing): (panel, name) to the latest value */
    std::map<std::pair<std::string, std::string>, std::string> panelQueued;
    std::atomic<bool> stopping{false};
    std::atomic<ExtensionHost::State> state{ExtensionHost::State::Starting};
    /** The event kinds it subscribed to (EventBits) */
    std::atomic<std::uint32_t> subscribed{0};
    /** What the user granted it (ExtensionPermission bits) */
    std::atomic<std::uint32_t> permissions{0};
    /** Its own folder: a relative program it runs is there */
    std::string folder;
    /** The program it's waiting for, if any: stopping it ends that too */
    std::mutex processMutex;
    cm::Process* process = nullptr;

    // Its thread only
    wasmtime_component_t* component = nullptr;
    wasmtime_store_t* store = nullptr;
    wasmtime_component_instance_t instance{};
    wasmtime_component_func_t activate{};
    wasmtime_component_func_t runCommand{};
    wasmtime_component_func_t onEvent{};
    wasmtime_component_func_t onPanelEvent{};
    bool hasRunCommand = false;
    bool hasOnEvent = false;
    bool hasOnPanelEvent = false;
    /** When the call in progress started, moved on by time spent waiting for the UI */
    Clock::time_point callStart;
    /** Why the call in progress was interrupted, when it was the host that did it */
    std::string interrupted;
    /**
     * What the call in progress has sent the UI: log lines, messages, commands, status items. Past the limit they're
     * dropped. Its output comes from other threads, so atomic
     */
    std::atomic<int> sentThisCall{0};

    // What it wrote to stdout and stderr, short of a line end. wasmtime's WASI writes them from its own worker
    // threads, so they're guarded
    std::mutex outputMutex;
    std::string stdoutLine;
    std::string stderrLine;

    wasmtime_context_t* context() const { return wasmtime_store_context(store); }

    /** Counts one thing sent to the UI against the call's limit: false if it's to be dropped */
    bool spend()
    {
        const int sent = ++sentThisCall;
        const int limit = host->limits.postsPerCall;
        if (sent == limit + 1)
            host->toUi([host = host, id = id] {
                if (host->services.log)
                    host->services.log(id, ExtensionLevel::Warning, "(the rest of what this call sent was dropped)");
            });
        return sent <= limit;
    }

    /** Posts [task] to the UI thread, if the call's limit allows */
    void send(std::function<void()> task)
    {
        if (spend())
            host->toUi(std::move(task));
    }

    void log(ExtensionLevel level, const std::string& message)
    {
        send([host = host, id = id, level, message = clip(message, maxMessage)] {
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
            // One that never ends goes as it is, rather than growing without end
            if (line.size() > maxPendingLine)
                lines.push_back(std::exchange(line, {}));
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
     * Runs [ask] on the UI thread and waits until it replies, which can be later (a quick pick waits for the user).
     * Nullopt if the extension is stopped meanwhile. The wait doesn't count toward the call's time limit
     */
    template <typename T>
    std::optional<T> askUi(std::function<void(ExtensionReply<T>)> ask)
    {
        struct Answer {
            bool done = false;
            T value{};
        };
        auto answer = std::make_shared<Answer>();
        const Clock::time_point asked = Clock::now();
        // The task, and the reply it hands on, keep the extension alive until they're gone
        host->toUi([self = selfRef.lock(), answer, ask = std::move(ask)] {
            if (!self)
                return;
            ask([self, answer](T value) {
                {
                    std::lock_guard lock(self->mutex);
                    if (answer->done)
                        return;
                    answer->done = true;
                    answer->value = std::move(value);
                }
                self->wake.notify_all();
            });
        });
        std::unique_lock lock(mutex);
        wake.wait(lock, [&] { return answer->done || stopping.load(); });
        callStart += Clock::now() - asked;
        if (!answer->done)
            return std::nullopt;
        return answer->value;
    }

    /** [askUi] for an answer the UI has at once */
    template <typename T>
    std::optional<T> askUiNow(std::function<T()> ask)
    {
        return askUi<T>([ask = std::move(ask)](ExtensionReply<T> reply) { reply(ask()); });
    }
};

namespace {

Extension* extensionOf(wasmtime_context_t* context)
{
    return static_cast<Extension*>(wasmtime_context_get_data(context));
}

wasmtime_error_t* stoppedError()
{
    return wasmtime_error_new("the extension was stopped");
}

/**
 * A host function: [fn] gets the extension, the arguments and where its result goes. A wrong number or shape of
 * arguments traps the extension, instead of reading the wrong thing
 */
template <auto Fn>
wasmtime_error_t* hostFunc(void*, wasmtime_context_t* context, const wasmtime_component_func_type_t*, Val* args,
                           std::size_t count, Val* results, std::size_t resultCount)
{
    try {
        std::vector<const Val*> list;
        for (std::size_t i = 0; i < count; ++i)
            list.push_back(&args[i]);
        return Fn(*extensionOf(context), list, results, resultCount);
    } catch (const BadArguments&) {
        return wasmtime_error_new("codeman host: called with the wrong arguments");
    }
}

void checkShape(const std::vector<const Val*>& args, std::size_t count, std::size_t results, std::size_t wantResults)
{
    if (args.size() != count || results != wantResults)
        throw BadArguments{};
}

// --- host ---

wasmtime_error_t* hostLog(Extension& ext, const std::vector<const Val*>& args, Val*, std::size_t results)
{
    checkShape(args, 2, results, 0);
    ext.log(levelOf(*args[0]), stringOf(*args[1]));
    return nullptr;
}

wasmtime_error_t* hostShowMessage(Extension& ext, const std::vector<const Val*>& args, Val*, std::size_t results)
{
    checkShape(args, 2, results, 0);
    ext.send([host = ext.host, id = ext.id, level = levelOf(*args[0]), message = clip(stringOf(*args[1]), maxMessage)] {
        if (host->services.showMessage)
            host->services.showMessage(id, level, message);
    });
    return nullptr;
}

wasmtime_error_t* hostRegisterCommand(Extension& ext, const std::vector<const Val*>& args, Val* out,
                                      std::size_t results)
{
    checkShape(args, 2, results, 1);
    const std::string id = stringOf(*args[0]);
    const std::string title = clip(stringOf(*args[1]), maxTitle);
    const std::string prefix = ext.id + ".";
    if (id.size() <= prefix.size() || id.compare(0, prefix.size(), prefix) != 0 || id.size() > maxTitle) {
        out[0] = errVal("a command's id must start with \"" + prefix + "\": " + clip(id, maxTitle));
        return nullptr;
    }
    if (title.empty()) {
        out[0] = errVal("command " + id + " needs a title");
        return nullptr;
    }
    ext.send([host = ext.host, ext = ext.id, id, title] {
        if (host->services.registerCommand)
            host->services.registerCommand(ext, id, title);
    });
    out[0] = okVal();
    return nullptr;
}

wasmtime_error_t* hostExecuteCommand(Extension& ext, const std::vector<const Val*>& args, Val* out,
                                     std::size_t results)
{
    checkShape(args, 1, results, 1);
    const std::optional<bool> ran = ext.askUiNow<bool>([host = ext.host, ext = ext.id, command = stringOf(*args[0])] {
        return host->services.executeCommand && host->services.executeCommand(ext, command);
    });
    if (!ran)
        return stoppedError();
    out[0] = boolVal(*ran);
    return nullptr;
}

// --- workspace ---

wasmtime_error_t* hostRoot(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 0, results, 1);
    const auto root = ext.askUiNow<std::optional<std::string>>([host = ext.host]() -> std::optional<std::string> {
        return host->services.root ? host->services.root() : std::nullopt;
    });
    if (!root)
        return stoppedError();
    out[0] = optionVal(*root ? std::optional<Val>(stringVal(**root)) : std::nullopt);
    return nullptr;
}

/** What a workspace call that can fail gives back: an error, or the value */
template <typename T>
struct Outcome {
    std::string error;
    T value{};
};

wasmtime_error_t* hostReadFile(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 1, results, 1);
    const auto got = ext.askUiNow<Outcome<std::string>>([host = ext.host, ext = ext.id, path = stringOf(*args[0])] {
        Outcome<std::string> o;
        o.error = host->services.readFile ? host->services.readFile(ext, path, o.value) : "not available";
        return o;
    });
    if (!got)
        return stoppedError();
    out[0] = got->error.empty() ? okVal(stringVal(got->value)) : errVal(got->error);
    return nullptr;
}

wasmtime_error_t* hostWriteFile(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 2, results, 1);
    const auto error = ext.askUiNow<std::string>(
        [host = ext.host, ext = ext.id, path = stringOf(*args[0]), content = stringOf(*args[1])] {
            return host->services.writeFile ? host->services.writeFile(ext, path, content) : "not available";
        });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostListDir(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 1, results, 1);
    const auto got = ext.askUiNow<Outcome<std::vector<ExtensionDirEntry>>>(
        [host = ext.host, ext = ext.id, path = stringOf(*args[0])] {
            Outcome<std::vector<ExtensionDirEntry>> o;
            o.error = host->services.listDir ? host->services.listDir(ext, path, o.value) : "not available";
            return o;
        });
    if (!got)
        return stoppedError();
    if (!got->error.empty()) {
        out[0] = errVal(got->error);
        return nullptr;
    }
    std::vector<Val> entries;
    for (const ExtensionDirEntry& e : got->value)
        entries.push_back(recordVal({{"name", stringVal(e.name)}, {"is-dir", boolVal(e.dir)}}));
    out[0] = okVal(listVal(std::move(entries)));
    return nullptr;
}

wasmtime_error_t* hostDocuments(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 0, results, 1);
    const auto docs = ext.askUiNow<std::vector<std::string>>([host = ext.host] {
        return host->services.documents ? host->services.documents() : std::vector<std::string>{};
    });
    if (!docs)
        return stoppedError();
    std::vector<Val> items;
    for (const std::string& d : *docs)
        items.push_back(stringVal(d));
    out[0] = listVal(std::move(items));
    return nullptr;
}

wasmtime_error_t* hostSelection(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 0, results, 1);
    const auto got = ext.askUiNow<std::optional<ExtensionSelection>>(
        [host = ext.host]() -> std::optional<ExtensionSelection> {
            return host->services.selection ? host->services.selection() : std::nullopt;
        });
    if (!got)
        return stoppedError();
    if (!*got) {
        out[0] = optionVal(std::nullopt);
        return nullptr;
    }
    const ExtensionSelection& s = **got;
    out[0] = optionVal(recordVal(
        {{"path", stringVal(s.path)}, {"anchor", positionVal(s.anchor)}, {"caret", positionVal(s.caret)}}));
    return nullptr;
}

wasmtime_error_t* hostOpen(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 2, results, 1);
    const Val& line = need(*args[1], WASMTIME_COMPONENT_OPTION);
    std::optional<std::uint32_t> at;
    if (line.of.option)
        at = u32Of(*line.of.option);
    const auto error = ext.askUiNow<std::string>([host = ext.host, ext = ext.id, path = stringOf(*args[0]), at] {
        return host->services.open ? host->services.open(ext, path, at) : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostApplyEdits(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 2, results, 1);
    const Val& list = need(*args[1], WASMTIME_COMPONENT_LIST);
    std::vector<ExtensionEdit> edits;
    for (std::size_t i = 0; i < list.of.list.size; ++i) {
        const Val& edit = list.of.list.data[i];
        const Val& range = field(edit, "range");
        edits.push_back({positionOf(field(range, "start")), positionOf(field(range, "end")), stringOf(field(edit, "text"))});
    }
    const auto error = ext.askUiNow<std::string>(
        [host = ext.host, ext = ext.id, path = stringOf(*args[0]), edits = std::move(edits)] {
            return host->services.applyEdits ? host->services.applyEdits(ext, path, edits) : "not available";
        });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostSubscribe(Extension& ext, const std::vector<const Val*>& args, Val*, std::size_t results)
{
    checkShape(args, 1, results, 0);
    const Val& flags = need(*args[0], WASMTIME_COMPONENT_FLAGS);
    std::uint32_t bits = 0;
    for (std::size_t i = 0; i < flags.of.flags.size; ++i) {
        const std::string name = text(flags.of.flags.data[i]);
        bits |= name == "opened"  ? OpenedBit
                : name == "saved"   ? SavedBit
                : name == "changed" ? ChangedBit
                : name == "closed"  ? ClosedBit
                : name == "project" ? ProjectBit
                                    : 0u;
    }
    ext.subscribed = bits;
    return nullptr;
}

// --- window ---

wasmtime_error_t* hostSetStatus(Extension& ext, const std::vector<const Val*>& args, Val*, std::size_t results)
{
    checkShape(args, 4, results, 0);
    const Val& command = need(*args[3], WASMTIME_COMPONENT_OPTION);
    std::optional<std::string> run;
    if (command.of.option)
        run = stringOf(*command.of.option);
    ext.send([host = ext.host, ext = ext.id, id = clip(stringOf(*args[0]), maxTitle),
              label = clip(stringOf(*args[1]), maxTitle), tooltip = clip(stringOf(*args[2]), maxMessage), run] {
        if (host->services.setStatus)
            host->services.setStatus(ext, id, label, tooltip, run);
    });
    return nullptr;
}

wasmtime_error_t* hostQuickPick(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 2, results, 1);
    const Val& list = need(*args[1], WASMTIME_COMPONENT_LIST);
    std::vector<std::string> items;
    for (std::size_t i = 0; i < list.of.list.size && i < maxPickItems; ++i)
        items.push_back(clip(stringOf(list.of.list.data[i]), maxTitle));
    const auto chosen = ext.askUi<std::optional<std::uint32_t>>(
        [host = ext.host, ext = ext.id, title = clip(stringOf(*args[0]), maxTitle),
         items = std::move(items)](ExtensionReply<std::optional<std::uint32_t>> reply) {
            if (host->services.quickPick)
                host->services.quickPick(ext, title, items, std::move(reply));
            else
                reply(std::nullopt);
        });
    if (!chosen)
        return stoppedError();
    out[0] = optionVal(*chosen ? std::optional<Val>(u32Val(**chosen)) : std::nullopt);
    return nullptr;
}

wasmtime_error_t* hostInput(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 3, results, 1);
    const auto typed = ext.askUi<std::optional<std::string>>(
        [host = ext.host, ext = ext.id, title = clip(stringOf(*args[0]), maxTitle),
         placeholder = clip(stringOf(*args[1]), maxTitle),
         value = clip(stringOf(*args[2]), maxMessage)](ExtensionReply<std::optional<std::string>> reply) {
            if (host->services.input)
                host->services.input(ext, title, placeholder, value, std::move(reply));
            else
                reply(std::nullopt);
        });
    if (!typed)
        return stoppedError();
    out[0] = optionVal(*typed ? std::optional<Val>(stringVal(**typed)) : std::nullopt);
    return nullptr;
}

// --- Running it ---

// --- permissions, programs, the network, servers and debug adapters ---

Val s32Val(std::int32_t n)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_S32;
    v.of.s32 = n;
    return v;
}

Val u16Val(std::uint16_t n)
{
    Val v{};
    v.kind = WASMTIME_COMPONENT_U16;
    v.of.u16 = n;
    return v;
}

std::vector<std::string> stringsOf(const Val& v)
{
    const Val& list = need(v, WASMTIME_COMPONENT_LIST);
    std::vector<std::string> out;
    for (std::size_t i = 0; i < list.of.list.size; ++i)
        out.push_back(stringOf(list.of.list.data[i]));
    return out;
}

std::optional<std::string> optionalString(const Val& v)
{
    const Val& option = need(v, WASMTIME_COMPONENT_OPTION);
    if (!option.of.option)
        return std::nullopt;
    return stringOf(*option.of.option);
}

/** [bytes] as UTF-8: what isn't is replaced with U+FFFD, as a component's strings must be UTF-8 */
std::string validUtf8(const std::string& bytes)
{
    std::string out;
    out.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size();) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        const std::size_t extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 4;
        bool ok = extra < 4 && i + extra < bytes.size();
        char32_t cp = extra == 0 ? c : c & (0x3F >> extra);
        for (std::size_t k = 1; ok && k <= extra; ++k) {
            if ((static_cast<unsigned char>(bytes[i + k]) & 0xC0) != 0x80)
                ok = false;
            else
                cp = (cp << 6) | (static_cast<unsigned char>(bytes[i + k]) & 0x3F);
        }
        // Overlong forms, surrogates and past U+10FFFF aren't UTF-8 either
        if (ok && ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
                   (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF))
            ok = false;
        if (ok) {
            out.append(bytes, i, extra + 1);
            i += extra + 1;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

/** Empty if [ext] has [bit], else why not, for its result's error */
std::string lacks(const Extension& ext, std::uint32_t bit)
{
    if (ext.permissions & bit)
        return {};
    for (std::size_t i = 0; i < std::size(permissionNames); ++i)
        if (bit == 1u << i)
            return "the extension doesn't have the " + std::string(permissionNames[i]) +
                   " permission: ask for it in the manifest's \"permissions\"";
    return "not permitted";
}

/** A relative program with a folder in it ("bin/zls") is in the extension's own folder; anything else is as given */
std::string resolveProgram(const Extension& ext, const std::string& program)
{
    const std::filesystem::path given(program);
    if (given.is_absolute() || !given.has_parent_path() || ext.folder.empty())
        return program;
    return (std::filesystem::path(ext.folder) / given).lexically_normal().string();
}

/**
 * Runs [argv] to its end, with [input] on its stdin, and its stdout and stderr together, up to [cap] bytes (the rest
 * is read and dropped). Stopping the extension kills it. The wait doesn't count toward the call's time limit
 */
struct RunResult {
    std::string error;
    int exitCode = -1;
    std::string output;
    bool truncated = false;
    /** The last bytes of all of it, cut or not: what a program ends with (curl's status) */
    std::string tail;
};
RunResult runProgram(Extension& ext, const std::vector<std::string>& argv, const std::string& cwd,
                     const std::optional<std::string>& input, std::size_t cap)
{
    RunResult result;
    const Clock::time_point began = Clock::now();
    ProcessOptions options;
    options.workingDir = cwd;
    options.mergeErrors = true;
    options.tree = true;
    options.session = true;
    std::unique_ptr<Process> process = Process::start(argv, options);
    if (!process) {
        result.error = "couldn't start " + argv[0];
        return result;
    }
    {
        std::lock_guard lock(ext.processMutex);
        ext.process = process.get();
        if (ext.stopping)
            process->terminate();
    }
    std::thread writer([&] {
        if (input)
            process->write(*input);
        process->closeInput();
    });
    char buffer[16384];
    while (const std::size_t n = process->read(buffer, sizeof buffer)) {
        const std::size_t room = cap - std::min(cap, result.output.size());
        result.output.append(buffer, std::min(n, room));
        if (n > room)
            result.truncated = true;
        result.tail.append(buffer, n);
        if (result.tail.size() > 256)
            result.tail.erase(0, result.tail.size() - 256);
    }
    writer.join();
    result.exitCode = process->wait();
    {
        std::lock_guard lock(ext.processMutex);
        ext.process = nullptr;
    }
    ext.callStart += Clock::now() - began;
    return result;
}

wasmtime_error_t* hostPermissions(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 0, results, 1);
    std::vector<std::string_view> names;
    for (std::size_t i = 0; i < std::size(permissionNames); ++i)
        if (ext.permissions & (1u << i))
            names.push_back(permissionNames[i]);
    Val v{};
    v.kind = WASMTIME_COMPONENT_FLAGS;
    wasmtime_component_valflags_new_uninit(&v.of.flags, names.size());
    for (std::size_t i = 0; i < names.size(); ++i)
        wasm_name_new(&v.of.flags.data[i], names[i].size(), names[i].data());
    out[0] = v;
    return nullptr;
}

wasmtime_error_t* hostRun(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 4, results, 1);
    std::vector<std::string> argv = stringsOf(*args[1]);
    argv.insert(argv.begin(), stringOf(*args[0]));
    const std::optional<std::string> cwd = optionalString(*args[2]);
    const std::optional<std::string> input = optionalString(*args[3]);
    if (std::string why = lacks(ext, PermissionProcess); !why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    if (argv[0].empty()) {
        out[0] = errVal("no program");
        return nullptr;
    }
    argv[0] = resolveProgram(ext, argv[0]);
    RunResult run = runProgram(ext, argv, cwd.value_or(std::string()), input, ext.host->limits.outputBytes);
    if (ext.stopping)
        return stoppedError();
    if (!run.error.empty()) {
        out[0] = errVal(run.error);
        return nullptr;
    }
    out[0] = okVal(recordVal({{"exit-code", s32Val(run.exitCode)},
                              {"output", stringVal(validUtf8(run.output))},
                              {"truncated", boolVal(run.truncated)}}));
    return nullptr;
}

/** A header name: a token, so it can't start an option or a file name for curl ("@file") */
bool isToken(const std::string& s)
{
    static constexpr std::string_view extra = "!#$%&'*+-.^_`|~";
    return !s.empty() && s.size() <= 256 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isalnum(c) || extra.find(char(c)) != std::string_view::npos;
    });
}

wasmtime_error_t* hostFetch(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 1, results, 1);
    const Val& request = *args[0];
    const std::string method = stringOf(field(request, "method"));
    const std::string url = stringOf(field(request, "url"));
    std::vector<std::pair<std::string, std::string>> headers;
    const Val& list = need(field(request, "headers"), WASMTIME_COMPONENT_LIST);
    for (std::size_t i = 0; i < list.of.list.size; ++i)
        headers.emplace_back(stringOf(field(list.of.list.data[i], "name")), stringOf(field(list.of.list.data[i], "value")));
    const std::optional<std::string> body = optionalString(field(request, "body"));
    auto fail = [&](const std::string& why) {
        out[0] = errVal(why);
        return nullptr;
    };
    if (std::string why = lacks(ext, PermissionNetwork); !why.empty())
        return fail(why);
    // http and https only: file:// would read what the files permission guards
    std::string scheme = url.substr(0, url.find(':'));
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if ((scheme != "http" && scheme != "https") || url.find_first_of("\r\n") != std::string::npos)
        return fail("only http and https URLs can be fetched");
    if (method.empty() || method.size() > 16 ||
        !std::all_of(method.begin(), method.end(), [](unsigned char c) { return c >= 'A' && c <= 'Z'; }))
        return fail("a method is upper-case letters (GET, POST)");
    for (const auto& [name, value] : headers)
        if (!isToken(name) || value.find_first_of("\r\n") != std::string::npos)
            return fail("a header can't be " + clip(name, 100));
    const std::string curl = findOnPath("curl");
    if (curl.empty())
        return fail("curl wasn't found, and CodeMan makes requests with it");
    // A marker after the body, with the status after it: the body can be anything
    std::random_device random;
    char marker[40];
    std::snprintf(marker, sizeof marker, "\n--codeman-%08x%08x--", random(), random());
    const auto& limits = ext.host->limits;
    // -q first: no ~/.curlrc. --globoff: brackets in the URL are the URL's
    std::vector<std::string> argv = {curl, "-q", "--silent", "--show-error", "--globoff", "--location",
                                     "--proto", "=http,https", "--proto-redir", "=http,https", "--max-redirs", "10",
                                     "--max-time", std::to_string(limits.fetchTime.count()), "--request", method,
                                     "--write-out", std::string(marker) + "%{http_code}", "--url", url};
    for (const auto& [name, value] : headers) {
        argv.push_back("--header");
        argv.push_back(name + ": " + value);
    }
    if (body) {
        argv.push_back("--data-binary");
        argv.push_back("@-");
    }
    RunResult run = runProgram(ext, argv, {}, body, limits.outputBytes);
    if (ext.stopping)
        return stoppedError();
    if (!run.error.empty())
        return fail(run.error);
    // The status is at the end, past the cut if there was one
    const std::size_t inTail = run.tail.rfind(marker);
    std::size_t at = run.output.rfind(marker);
    if (run.exitCode != 0 || inTail == std::string::npos) {
        // curl's own message is the last line
        std::string message = run.output.substr(0, at == std::string::npos ? run.output.size() : at);
        while (!message.empty() && (message.back() == '\n' || message.back() == '\r'))
            message.pop_back();
        message = message.substr(message.rfind('\n') == std::string::npos ? 0 : message.rfind('\n') + 1);
        return fail(clip(validUtf8(message.empty() ? "the request failed" : message), maxMessage));
    }
    const int status = std::atoi(run.tail.c_str() + inTail + std::strlen(marker));
    if (at == std::string::npos)
        at = run.output.size();
    std::string content = run.output.substr(0, at);
    const bool truncated = run.truncated;
    out[0] = okVal(recordVal({{"status", u16Val(std::uint16_t(status))},
                              {"body", stringVal(validUtf8(content))},
                              {"truncated", boolVal(truncated)}}));
    return nullptr;
}

/** Checks an id the extension names something by: "<ext>.<name>", short */
std::string badId(const Extension& ext, const std::string& id)
{
    const std::string prefix = ext.id + ".";
    if (id.size() <= prefix.size() || id.compare(0, prefix.size(), prefix) != 0 || id.size() > maxTitle)
        return "an id must start with \"" + prefix + "\"";
    return {};
}

wasmtime_error_t* hostRegisterServer(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 1, results, 1);
    const Val& v = *args[0];
    ExtensionLanguageServer server{stringOf(field(v, "id")), clip(stringOf(field(v, "name")), maxTitle),
                                   stringsOf(field(v, "languages")), stringsOf(field(v, "command")),
                                   optionalString(field(v, "initialization-options")).value_or(std::string()),
                                   optionalString(field(v, "settings")).value_or(std::string())};
    std::string why = lacks(ext, PermissionProcess);
    if (why.empty())
        why = badId(ext, server.id);
    if (why.empty() && (server.command.empty() || server.command[0].empty()))
        why = "a server needs a command";
    if (why.empty() && server.languages.empty())
        why = "a server needs a language to serve";
    if (!why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    server.command[0] = resolveProgram(ext, server.command[0]);
    if (server.name.empty())
        server.name = server.id;
    const auto error = ext.askUiNow<std::string>([host = ext.host, id = ext.id, server = std::move(server)] {
        return host->services.registerLanguageServer ? host->services.registerLanguageServer(id, server) : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostRegisterAdapter(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 1, results, 1);
    const Val& v = *args[0];
    ExtensionDebugAdapter adapter{stringOf(field(v, "id")), clip(stringOf(field(v, "name")), maxTitle),
                                  stringsOf(field(v, "command"))};
    std::string why = lacks(ext, PermissionProcess);
    if (why.empty())
        why = badId(ext, adapter.id);
    if (why.empty() && (adapter.command.empty() || adapter.command[0].empty()))
        why = "an adapter needs a command";
    if (!why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    adapter.command[0] = resolveProgram(ext, adapter.command[0]);
    if (adapter.name.empty())
        adapter.name = adapter.id;
    const auto error = ext.askUiNow<std::string>([host = ext.host, id = ext.id, adapter = std::move(adapter)] {
        return host->services.registerDebugAdapter ? host->services.registerDebugAdapter(id, adapter) : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostStartDebugging(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 3, results, 1);
    const std::string adapter = stringOf(*args[0]);
    const std::string name = clip(stringOf(*args[1]), maxTitle);
    const std::string configuration = stringOf(*args[2]);
    std::string why = lacks(ext, PermissionProcess);
    if (why.empty())
        why = badId(ext, adapter);
    if (!why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    const auto error = ext.askUiNow<std::string>([host = ext.host, id = ext.id, adapter, name, configuration] {
        return host->services.startDebugging ? host->services.startDebugging(id, adapter, name, configuration)
                                             : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}


// --- tool windows ---

/** [text] as a JSON object, for a panel's data */
std::string panelData(const std::string& text, nlohmann::json& data)
{
    if (text.size() > maxPanelData)
        return "the data is over 4 MB";
    try {
        data = text.empty() ? nlohmann::json::object() : nlohmann::json::parse(text);
    } catch (const nlohmann::json::exception& e) {
        return std::string("the data isn't JSON: ") + e.what();
    }
    return data.is_object() ? std::string() : "the data must be a JSON object";
}

wasmtime_error_t* hostSetPanel(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 3, results, 1);
    const std::string id = stringOf(*args[0]);
    // Parsed here, on its thread, and its time counts toward the call's
    auto root = std::make_shared<PanelNode>();
    std::string why = parsePanel(stringOf(*args[1]), *root);
    nlohmann::json data;
    if (why.empty())
        why = panelData(stringOf(*args[2]), data);
    if (!why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    const auto error = ext.askUiNow<std::string>([host = ext.host, ext = ext.id, id, root = std::shared_ptr<const PanelNode>(root),
                                                  data = std::move(data)] {
        return host->services.setPanel ? host->services.setPanel(ext, id, root, data) : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
    return nullptr;
}

wasmtime_error_t* hostUpdatePanel(Extension& ext, const std::vector<const Val*>& args, Val* out, std::size_t results)
{
    checkShape(args, 2, results, 1);
    const std::string id = stringOf(*args[0]);
    nlohmann::json data;
    if (std::string why = panelData(stringOf(*args[1]), data); !why.empty()) {
        out[0] = errVal(why);
        return nullptr;
    }
    const auto error = ext.askUiNow<std::string>([host = ext.host, ext = ext.id, id, data = std::move(data)] {
        return host->services.updatePanel ? host->services.updatePanel(ext, id, data) : "not available";
    });
    if (!error)
        return stoppedError();
    out[0] = error->empty() ? okVal() : errVal(*error);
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
 * Calls [fn]. For one that returns result<_, string> ([returnsResult]): nullopt if it returned ok, else the error it
 * returned. A trap (or an interruption) sets [trapped] with why: the instance can't be entered again
 */
std::optional<std::string> callExport(Extension& ext, wasmtime_component_func_t& fn, std::vector<Val> args,
                                      std::string& trapped, bool returnsResult = true)
{
    ext.callStart = Clock::now();
    ext.interrupted.clear();
    ext.sentThisCall = 0;
    wasmtime_context_set_epoch_deadline(ext.context(), 1);
    ext.host->callStarted();
    Val result{};
    wasmtime_error_t* error = wasmtime_component_func_call(&fn, ext.context(), args.data(), args.size(), &result,
                                                           returnsResult ? 1 : 0);
    ext.host->callEnded();
    ext.flushOutput();
    for (Val& arg : args)
        wasmtime_component_val_delete(&arg);
    if (error) {
        const std::string message = takeMessage(error);
        trapped = failure(ext, message);
        if (trapped != message)
            ext.log(ExtensionLevel::Error, message);
        return trapped;
    }
    std::optional<std::string> returned;
    if (returnsResult && result.kind == WASMTIME_COMPONENT_RESULT && !result.of.result.is_ok) {
        const Val* v = result.of.result.val;
        returned = v && v->kind == WASMTIME_COMPONENT_STRING ? text(v->of.string) : std::string("failed");
    }
    if (returnsResult)
        wasmtime_component_val_delete(&result);
    return returned;
}

/** A call made from the extension's queue: a trap stops it, an error it returns is shown */
void runJob(Extension& e, wasmtime_component_func_t& fn, std::vector<Val> args, bool returnsResult)
{
    std::string trapped;
    std::optional<std::string> failed = callExport(e, fn, std::move(args), trapped, returnsResult);
    if (!trapped.empty()) {
        e.state = ExtensionHost::State::Stopped;
        report(e.host, e.id, e.stopping ? std::string() : trapped);
    } else if (failed) {
        e.host->toUi([host = e.host, id = e.id, message = clip(*failed, maxMessage)] {
            if (host->services.showMessage)
                host->services.showMessage(id, ExtensionLevel::Error, message);
        });
    }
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
    ext.hasOnEvent = exportedFunc(ext, "on-event", ext.onEvent);
    ext.hasOnPanelEvent = exportedFunc(ext, "on-panel-event", ext.onPanelEvent);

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

/** Queues [job] on [ext]'s thread, unless it's quitting */
void queue(const std::shared_ptr<Extension>& ext, std::function<void()> job)
{
    {
        std::lock_guard lock(ext->mutex);
        if (ext->quit)
            return;
        ext->jobs.push_back(std::move(job));
    }
    ext->wake.notify_all();
}

} // namespace

void ExtensionHost::Impl::stopExtension(const std::shared_ptr<Extension>& ext)
{
    ext->stopping = true;
    {
        std::lock_guard lock(ext->processMutex);
        if (ext->process)
            ext->process->terminate();
    }
    {
        std::lock_guard lock(ext->mutex);
        ext->quit = true;
    }
    ext->wake.notify_all();
    if (ext->thread.joinable())
        ext->thread.join();
}

std::shared_ptr<Extension> ExtensionHost::Impl::find(const std::string& id) const
{
    std::lock_guard lock(mutex);
    for (const auto& e : extensions)
        if (e->id == id)
            return e;
    return nullptr;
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
    using Fn = std::pair<std::string_view, wasmtime_component_func_callback_t>;
    auto define = [root](std::string_view name, std::initializer_list<Fn> functions) {
        wasmtime_component_linker_instance_t* instance = nullptr;
        if (wasmtime_error_t* error =
                wasmtime_component_linker_instance_add_instance(root, name.data(), name.size(), &instance))
            takeMessage(error);
        if (!instance)
            return;
        for (const auto& [fn, callback] : functions)
            if (wasmtime_error_t* error =
                    wasmtime_component_linker_instance_add_func(instance, fn.data(), fn.size(), callback, nullptr, nullptr))
                takeMessage(error);
        wasmtime_component_linker_instance_delete(instance);
    };
    define(typesInterface, {});
    define(hostInterface, {{"log", hostFunc<hostLog>},
                           {"show-message", hostFunc<hostShowMessage>},
                           {"register-command", hostFunc<hostRegisterCommand>},
                           {"execute-command", hostFunc<hostExecuteCommand>},
                           {"granted", hostFunc<hostPermissions>}});
    define(workspaceInterface, {{"root", hostFunc<hostRoot>},
                                {"read-file", hostFunc<hostReadFile>},
                                {"write-file", hostFunc<hostWriteFile>},
                                {"list-dir", hostFunc<hostListDir>},
                                {"documents", hostFunc<hostDocuments>},
                                {"current-selection", hostFunc<hostSelection>},
                                {"open", hostFunc<hostOpen>},
                                {"apply-edits", hostFunc<hostApplyEdits>},
                                {"subscribe", hostFunc<hostSubscribe>}});
    define(windowInterface, {{"set-status", hostFunc<hostSetStatus>},
                             {"quick-pick", hostFunc<hostQuickPick>},
                             {"input", hostFunc<hostInput>},
                             {"set-panel", hostFunc<hostSetPanel>},
                             {"update-panel", hostFunc<hostUpdatePanel>}});
    define(processInterface, {{"run", hostFunc<hostRun>}});
    define(networkInterface, {{"fetch", hostFunc<hostFetch>}});
    define(debugInterface, {{"register-language-server", hostFunc<hostRegisterServer>},
                            {"register-debug-adapter", hostFunc<hostRegisterAdapter>},
                            {"start-debugging", hostFunc<hostStartDebugging>}});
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
            std::lock_guard lock(ext->processMutex);
            if (ext->process)
                ext->process->terminate();
        }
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
    start(id, std::move(component), 0, {});
}

void ExtensionHost::start(const std::string& id, std::string component, std::uint32_t permissions, std::string folder)
{
    stop(id);
    auto ext = std::make_shared<Extension>();
    ext->id = id;
    ext->permissions = permissions;
    ext->folder = std::move(folder);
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
    std::shared_ptr<Extension> ext = impl_->find(id);
    if (!ext)
        return;
    queue(ext, [raw = ext.get(), command] {
        Extension& e = *raw;
        if (e.state == State::Running && e.hasRunCommand)
            runJob(e, e.runCommand, {stringVal(command)}, true);
    });
}

void ExtensionHost::event(const ExtensionEvent& event)
{
    std::vector<std::shared_ptr<Extension>> all;
    {
        std::lock_guard lock(impl_->mutex);
        all = impl_->extensions;
    }
    const std::uint32_t bit = eventBit(event.kind);
    for (const auto& ext : all) {
        if (ext->state == State::Stopped || !(ext->subscribed & bit))
            continue;
        if (event.kind == ExtensionEvent::Kind::Changed) {
            std::lock_guard lock(ext->mutex);
            if (!ext->changedQueued.insert(event.path).second)
                continue; // one is waiting already
        }
        queue(ext, [raw = ext.get(), event] {
            Extension& e = *raw;
            if (event.kind == ExtensionEvent::Kind::Changed) {
                std::lock_guard lock(e.mutex);
                e.changedQueued.erase(event.path);
            }
            // Subscriptions can change between queueing and now
            if (e.state == State::Running && e.hasOnEvent && (e.subscribed & eventBit(event.kind)))
                runJob(e, e.onEvent, {eventVal(event)}, false);
        });
    }
}

void ExtensionHost::panelEvent(const std::string& id, const std::string& panel, const std::string& name,
                               const std::string& value, bool merge)
{
    std::shared_ptr<Extension> ext = impl_->find(id);
    if (!ext || ext->state == State::Stopped)
        return;
    const auto key = std::make_pair(panel, name);
    if (merge) {
        std::lock_guard lock(ext->mutex);
        const auto [it, added] = ext->panelQueued.insert_or_assign(key, value);
        if (!added)
            return; // the one queued sends this value instead
    }
    queue(ext, [raw = ext.get(), key, value, merge] {
        Extension& e = *raw;
        std::string latest = value;
        if (merge) {
            std::lock_guard lock(e.mutex);
            const auto it = e.panelQueued.find(key);
            if (it != e.panelQueued.end()) {
                latest = it->second;
                e.panelQueued.erase(it);
            }
        }
        if (e.state == State::Running && e.hasOnPanelEvent)
            runJob(e, e.onPanelEvent, {stringVal(key.first), stringVal(key.second), stringVal(latest)}, false);
    });
}

void ExtensionHost::stop(const std::string& id)
{
    if (std::shared_ptr<Extension> ext = impl_->find(id))
        impl_->stopExtension(ext);
}

void ExtensionHost::setPermissions(const std::string& id, std::uint32_t permissions)
{
    if (std::shared_ptr<Extension> ext = impl_->find(id))
        ext->permissions = permissions;
}

std::uint32_t ExtensionHost::permissions(const std::string& id) const
{
    std::shared_ptr<Extension> ext = impl_->find(id);
    return ext ? ext->permissions.load() : 0;
}

ExtensionHost::State ExtensionHost::state(const std::string& id) const
{
    std::shared_ptr<Extension> ext = impl_->find(id);
    return ext ? ext->state.load() : State::Stopped;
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
