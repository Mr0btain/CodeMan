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
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace cm {

struct PanelNode;

enum class ExtensionLevel { Info, Warning, Error };

/**
 * What an extension may do beyond its sandbox, as it asks in its manifest ("permissions") and the user grants: bits.
 * - files: read and write any file the user can, not only the project's (and the build files it can't otherwise)
 * - process: run programs, and start language servers and debug adapters
 * - network: HTTP requests
 * - commands: run any command, not only its own and the harmless ones
 * Process and files are as good as everything the user can do: the user is told so.
 */
enum ExtensionPermission : std::uint32_t {
    PermissionFiles = 1,
    PermissionProcess = 2,
    PermissionNetwork = 4,
    PermissionCommands = 8,
};
inline constexpr std::string_view permissionNames[] = {"files", "process", "network", "commands"};

/** "process" -> PermissionProcess; 0 for a name that isn't one */
inline std::uint32_t permissionBit(std::string_view name)
{
    for (std::size_t i = 0; i < std::size(permissionNames); ++i)
        if (permissionNames[i] == name)
            return 1u << i;
    return 0;
}

/** A language server an extension starts: its command, for the languages it serves */
struct ExtensionLanguageServer {
    /** "<ext>.<name>" */
    std::string id;
    std::string name;
    /** Language ids, as packs name them ("zig") */
    std::vector<std::string> languages;
    /** The program and its arguments; a relative program with a slash is in the extension's folder */
    std::vector<std::string> command;
    /** JSON, or empty */
    std::string initializationOptions;
    std::string settings;
};

/** A debug adapter an extension starts: one that speaks DAP on stdin and stdout */
struct ExtensionDebugAdapter {
    /** "<ext>.<name>" */
    std::string id;
    std::string name;
    std::vector<std::string> command;
};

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

    // Language servers and debug adapters (the host checks the process permission first). Each returns an error, or
    // empty
    /** Adds (or replaces) a server: it serves its languages' files from now on, in place of a pack's */
    std::function<std::string(const std::string& ext, const ExtensionLanguageServer& server)> registerLanguageServer;
    std::function<std::string(const std::string& ext, const ExtensionDebugAdapter& adapter)> registerDebugAdapter;
    /** Starts debugging with adapter [adapter] (one it added), sending [configuration] (JSON) as the launch request */
    std::function<std::string(const std::string& ext, const std::string& adapter, const std::string& name,
                              const std::string& configuration)>
        startDebugging;
    // Tool windows. [id] is one the extension's manifest declares. The markup is parsed and checked already
    std::function<std::string(const std::string& ext, const std::string& id, std::shared_ptr<const PanelNode> markup,
                              const nlohmann::json& data)>
        setPanel;
    std::function<std::string(const std::string& ext, const std::string& id, const nlohmann::json& data)> updatePanel;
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
    /** The most of a program's output, or an HTTP response, an extension gets; the rest is cut */
    std::size_t outputBytes = 16u << 20;
    /** How long an HTTP request may take */
    std::chrono::seconds fetchTime{120};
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
    /**
     * The same, granting it [permissions] (ExtensionPermission bits). [folder] is the extension's own: a relative
     * program it runs is in it
     */
    void start(const std::string& id, std::string component, std::uint32_t permissions, std::string folder);
    /** Changes what a running extension may do, from its next host call on */
    void setPermissions(const std::string& id, std::uint32_t permissions);
    std::uint32_t permissions(const std::string& id) const;
    /** Calls the extension's run-command with [command]; queued after anything it's doing */
    void runCommand(const std::string& id, const std::string& command);
    /**
     * Tells every running extension subscribed to [event]'s kind, on its thread. A Changed for a document already
     * waiting to be told is dropped, so a busy extension gets one per document
     */
    void event(const ExtensionEvent& event);
    /**
     * Calls the extension's on-panel-event: [name] from an element's on-* attribute ("shown" and "hidden" for the
     * window itself), with [value]. With [merge], one of the same panel and name still queued takes this value
     * instead of queueing another (a field's typing)
     */
    void panelEvent(const std::string& id, const std::string& panel, const std::string& name, const std::string& value,
                    bool merge = false);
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
