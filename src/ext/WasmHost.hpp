#pragma once

// Tier 2: code extensions, WebAssembly components run in wasmtime (sdk/wit/extension.wit is their API).
//
// Each extension is a sandbox of its own: its own store (memory, instance), its own thread, a memory limit, and a time
// limit on each call into it. A call that traps, runs too long or runs out of memory stops that extension; the rest of
// CodeMan carries on. The UI thread never waits for an extension: calls into one are queued on its thread, and what an
// extension asks of CodeMan runs on the UI thread through [ExtensionServices::post]. When it needs an answer, the
// extension's thread waits for it (and stops waiting if the extension is stopped).
//
// No UI here: the app supplies what the host API does, as [ExtensionServices].

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cm {

enum class ExtensionLevel { Info, Warning, Error };

/** A place in a document: lines and columns from 0, columns in bytes */
struct ExtensionPosition {
    std::uint32_t line = 0;
    std::uint32_t column = 0;
    bool operator==(const ExtensionPosition&) const = default;
};

struct ExtensionEdit {
    ExtensionPosition start;
    ExtensionPosition end;
    std::string text;
};

struct ExtensionSelection {
    std::string path;
    ExtensionPosition anchor;
    ExtensionPosition caret;
};

struct ExtensionDirEntry {
    std::string name;
    bool dir = false;
};

/** Something that happened, for extensions subscribed to its kind */
struct ExtensionEvent {
    enum class Kind { Opened, Saved, Changed, Closed, ProjectOpened, ProjectClosed };
    Kind kind = Kind::Opened;
    /** The document, or the project's folder; empty for ProjectClosed */
    std::string path;
};

/**
 * An answer the app gives later, once: what the user chose in a quick pick, say. Calling it again does nothing, and
 * so does calling it after the extension stopped
 */
template <typename T>
using ExtensionReply = std::function<void(T)>;

/**
 * What code extensions can do in the app. Each runs on the UI thread, through [post]; [ext] is the extension's id.
 * Unset ones do nothing (or answer false)
 */
struct ExtensionServices {
    /** Runs [task] on the UI thread, soon. Required */
    std::function<void(std::function<void()> task)> post;
    std::function<void(const std::string& ext, ExtensionLevel level, const std::string& message)> log;
    std::function<void(const std::string& ext, ExtensionLevel level, const std::string& message)> showMessage;
    /** A command it added (or retitled). The id starts with "<ext>." */
    std::function<void(const std::string& ext, const std::string& id, const std::string& title)> registerCommand;
    std::function<bool(const std::string& ext, const std::string& id)> executeCommand;

    // The workspace. Paths are the extension's, unchecked: the app keeps them inside the project. Each returns an
    // error, or empty for success
    std::function<std::optional<std::string>()> root;
    std::function<std::string(const std::string& ext, const std::string& path, std::string& text)> readFile;
    std::function<std::string(const std::string& ext, const std::string& path, const std::string& text)> writeFile;
    std::function<std::string(const std::string& ext, const std::string& path, std::vector<ExtensionDirEntry>& entries)>
        listDir;
    std::function<std::vector<std::string>()> documents;
    std::function<std::optional<ExtensionSelection>()> selection;
    std::function<std::string(const std::string& ext, const std::string& path, std::optional<std::uint32_t> line)> open;
    std::function<std::string(const std::string& ext, const std::string& path, const std::vector<ExtensionEdit>& edits)>
        applyEdits;

    // The window
    /** Item [id] of extension [ext] in the status bar; empty [text] removes it */
    std::function<void(const std::string& ext, const std::string& id, const std::string& text, const std::string& tooltip,
                       const std::optional<std::string>& command)>
        setStatus;
    /** Asks the user to pick one of [items]; [reply] gets its index, or nullopt if they closed it */
    std::function<void(const std::string& ext, const std::string& title, const std::vector<std::string>& items,
                       ExtensionReply<std::optional<std::uint32_t>> reply)>
        quickPick;
    /** Asks for a line of text; [reply] gets it, or nullopt if they cancelled */
    std::function<void(const std::string& ext, const std::string& title, const std::string& placeholder,
                       const std::string& value, ExtensionReply<std::optional<std::string>> reply)>
        input;

    /** It's running: loaded, and activate returned */
    std::function<void(const std::string& ext)> started;
    /** It stopped: it failed to load or activate, trapped, ran too long, or was stopped ([why] is empty then) */
    std::function<void(const std::string& ext, const std::string& why)> stopped;
};

struct ExtensionLimits {
    /** The most a linear memory of an extension's can grow to */
    std::uint64_t memoryBytes = 64ull << 20;
    /** How long one call into an extension may run, not counting time spent waiting for the app */
    std::chrono::milliseconds callTime{2000};
    /**
     * What one call can send the UI (log and output lines, messages, commands, status items); the rest is dropped,
     * with a note. Text is cut too: 8 KB for a message, 200 bytes for a title
     */
    int postsPerCall = 1000;
};

class ExtensionHost {
public:
    enum class State { Starting, Running, Stopped };

    explicit ExtensionHost(ExtensionServices services, ExtensionLimits limits = {});
    /** Stops every extension. Services aren't called after this returns */
    ~ExtensionHost();
    ExtensionHost(const ExtensionHost&) = delete;
    ExtensionHost& operator=(const ExtensionHost&) = delete;

    /** False when CodeMan was built without wasmtime (CODEMAN_WASM=OFF): start() then only reports that */
    static bool available();
    /** The wasmtime version built in, or empty */
    static std::string runtimeVersion();

    /**
     * Loads [component] (a .wasm file's bytes) as extension [id], on a thread of its own, and activates it. What
     * happens comes back through the services: started, or stopped with why. An extension already running with this
     * id is stopped first
     */
    void start(const std::string& id, std::string component);
    /** Calls the extension's run-command with [command]; queued after anything it's doing */
    void runCommand(const std::string& id, const std::string& command);
    /**
     * Tells every running extension subscribed to [event]'s kind, on its thread. A Changed for a document already
     * waiting to be told is dropped, so a busy extension gets one per document
     */
    void event(const ExtensionEvent& event);
    /** Stops it: a call in progress is interrupted. Waits for its thread */
    void stop(const std::string& id);

    State state(const std::string& id) const;
    /** The ids started, in order (stopped ones too, until started again) */
    std::vector<std::string> extensions() const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace cm
