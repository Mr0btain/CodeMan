#pragma once

// Debugging a run configuration through a debug adapter (gdb -i=dap, or lldb-dap):
//
// - Debug builds the configuration's target first (if it says to), then starts the adapter, initializes it, launches
//   the executable with the configuration's arguments, folder and environment, sends the breakpoints once the
//   adapter says it's initialized, and ends the configuration.
// - When the program stops (a breakpoint, a step, Pause), the threads and the stopped thread's frames are read. The
//   top frame with a source is chosen; its scopes and the first one's variables (Locals) are read at once, the rest
//   when they're opened. What was open stays open at the next stop, by its path of names.
// - Resume, Pause, Step Over, Step Into and Step Out act on the chosen thread: the stopped one, or another chosen
//   while paused. Stop ends the program and the adapter; for a process attached to, it detaches and leaves it running.
// - Run to Cursor goes on to a line: a breakpoint there, sent with the file's own until the next stop. Set Next
//   Statement moves the top frame to another line without running what's between (gotoTargets and goto, or gdb's
//   tbreak and jump, as gdb's DAP mode has no goto).
// - Attach: a running process, by its id, instead of launching. The stop that attaching makes is gone on from.
// - The adapter is chosen by what compiled the program (adapterOrder). With none on the system, the cpp pack's
//   CodeLLDB can be downloaded: on a thread, through the same installer as language servers.
// - Breakpoints (on lines, on functions, on C++ exceptions) changed while a session runs are sent at once; the
//   adapter's word on each (verified or not) is kept. A stop says which kind stopped it.
// - Watches: expressions evaluated in the chosen frame at each stop, shown above the scopes in the variables tree,
//   and opened like variables. They're the project's, kept with its session.
// - A variable's value can be set (setVariable); everything shown is read again after.
// - The adapter's output events go to the console, a line at a time: the program's stdout and stderr, and the
//   adapter's own messages.

#include "dap/DapClient.hpp"
#include "dap/Debugger.hpp"
#include "project/RunConfigs.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class Builds;
class Runs;
class Settings;

class Debugs {
public:
    enum class State { Idle, Building, Starting, Running, Paused, Exited, Failed };

    struct Thread {
        int id = 0;
        std::string name;
    };
    struct Frame {
        int id = 0;
        std::string name;
        /** Empty when the adapter knows no source (a library without debug information) */
        std::filesystem::path file;
        /** From 1, as DAP gives them; 0 without a source */
        int line = 0;
        int column = 0;
    };
    struct Variable {
        std::string name;
        std::string value;
        std::string type;
        /** Its children's reference; 0 when it has none */
        int reference = 0;
        /** A scope that's slow to read (registers): closed until opened */
        bool expensive = false;
        /** A watch that couldn't be evaluated: [value] says why */
        bool error = false;
    };
    /** A row of the variables tree: scopes at depth 0, their variables below */
    struct Row {
        /** Names from the scope down, joined with '\x1f': what stays open from stop to stop */
        std::string path;
        int depth = 0;
        Variable variable;
        bool scope = false;
        bool expanded = false;
        /** Opened, and its children haven't come yet */
        bool loading = false;
        /** The reference of what it's in (its scope's or its parent's), for setting its value; 0 when it can't be set */
        int parent = 0;
        /** A watch's own row: its index in watches() */
        int watch = -1;
    };
    /** The name of the watches' row, above the scopes */
    static constexpr const char* watchesName = "Watches";

    Debugs(tmui::App& app, Builds& builds, Runs& runs, Settings& settings, Breakpoints& breakpoints);
    ~Debugs();

    /** Debugs [config]; false (and onMessage says why) if it can't start */
    bool debug(const RunConfiguration& config, const std::filesystem::path& projectRoot, DebugToolchain toolchain);
    /**
     * Attaches to process [pid] ([name] for the status; [program] its executable, if known); false (and onMessage
     * says why) if it can't start
     */
    bool attach(int pid, const std::string& name, const std::filesystem::path& program,
                const std::filesystem::path& projectRoot, DebugToolchain toolchain);
    /** The adapter debugging code [toolchain] built would use: the user's settings, the system's, or the download */
    std::optional<DebugAdapter> findAdapter(DebugToolchain toolchain) const;

    /** What can be downloaded when there's no debugger ("CodeLLDB 1.12.3 (56 MB)"), or empty */
    std::string downloadable() const;
    /** Downloads it, on a thread; onDownloaded hears how it went */
    void download();
    void cancelDownload();
    bool downloading() const { return downloadThread_.joinable(); }
    /** "Downloading 40%", "Unpacking", or empty */
    const std::string& downloadProgress() const { return downloadProgress_; }
    /** The session attached to a running process, rather than launching one: Stop detaches */
    bool attached() const { return attached_; }
    /** A build finished: starts the session that waited for it */
    void buildFinished(bool ok);
    /**
     * Debugs a JVM configuration through an adapter listening on [port]: java-debug in JDT LS, or kotlin-lsp's
     * ([adapterId] "intellij_jvm", [adapterName] "kotlin-lsp"), with [launch] as the launch request's arguments (the
     * main class, its classpath, java): the workbench gets those from the server
     */
    bool debugJava(const RunConfiguration& config, const std::filesystem::path& projectRoot, int port, nlohmann::json launch,
                   const std::string& adapterId = "java", const std::string& adapterName = "java-debug");
    /**
     * Debugs with [adapter] as it is (a code extension's: its command, speaking DAP on stdio), sending [launch] as the
     * launch request's arguments. [name] is the session's; [adapterName] is for messages. False if it couldn't start
     */
    bool debugWith(const std::string& name, const std::filesystem::path& projectRoot, DebugAdapter adapter,
                   nlohmann::json launch, const std::string& adapterName);

    void resume();
    void pause();
    void stepOver();
    void stepInto();
    void stepOut();
    /** Goes on to [line] (from 0) of [file], stopping on the way at breakpoints */
    void runToCursor(const std::filesystem::path& file, int line);
    /**
     * Makes [line] (from 0) of [file] the next to run, in the top frame of the chosen thread. False, with [why], if it
     * can't (another file, a caller's frame chosen, an adapter without a way)
     */
    bool setNextStatement(const std::filesystem::path& file, int line, std::string& why);
    /** Ends the program and the adapter (or the build it waits for) */
    void stop();
    /** The project closed */
    void reset();

    /** Breakpoints in [file] changed: tells the adapter, if a session runs */
    void breakpointsChanged(const std::filesystem::path& file);
    /** The function breakpoints changed, or which exceptions stop the program */
    void functionBreakpointsChanged();
    void exceptionBreakpointsChanged();
    const Breakpoints& breakpoints() const { return breakpoints_; }
    /** Evaluates [expression] in the chosen frame, as the debug console does; the answer goes to the console */
    void evaluate(const std::string& expression);
    /**
     * Evaluates [expression] in the chosen frame while paused, in [context] ("watch", "hover"); [done] gets the result
     * (named after the expression) or why not. Not called if the program moves on first. False if not paused
     */
    bool evaluate(const std::string& expression, const std::string& context,
                  std::function<void(const Variable& result, const std::string& error)> done);
    /** Sets the variable at [path] to [value] (an expression); [done] gets why not, or nothing */
    void setValue(const std::string& path, const std::string& value, std::function<void(const std::string& error)> done);

    const std::vector<std::string>& watches() const { return watches_; }
    void setWatches(std::vector<std::string> watches);
    void addWatch(const std::string& expression);
    void removeWatch(std::size_t index);
    void editWatch(std::size_t index, const std::string& expression);
    /** The chosen frame's variables (the open scopes' own), by name, for values in the editor */
    std::vector<std::pair<std::string, std::string>> frameValues() const;

    State state() const { return state_; }
    /** A session runs or waits for its build: Stop applies */
    bool busy() const { return state_ == State::Building || state_ == State::Starting || state_ == State::Running || state_ == State::Paused; }
    bool paused() const { return state_ == State::Paused; }
    /** The configuration's name */
    const std::string& current() const { return current_; }
    /** The adapter in use: "gdb" or "lldb-dap" */
    const std::string& adapter() const { return adapter_.id; }

    const std::vector<Thread>& threads() const { return threads_; }
    int thread() const { return thread_; }
    /** Chooses another thread while paused: its frames are read, and stepping acts on it */
    void selectThread(int id);
    const std::vector<Frame>& frames() const { return frames_; }
    /** The chosen frame's index in frames(), or -1 */
    int frame() const { return frame_; }
    void selectFrame(int index);
    /** Where the chosen frame is, for the editor: an empty path when it has no source */
    std::pair<std::filesystem::path, int> location() const;

    /** The variables tree, flattened: scopes, and the children of what's open */
    std::vector<Row> rows() const;
    /** Opens or closes the row at [path] */
    void toggle(const std::string& path);

    /** The console's text so far */
    const std::string& console() const { return console_; }
    int exitCode() const { return exitCode_; }
    /** How many sessions have ended, and how many stops there were, for tests */
    int sessions() const { return sessions_; }
    int stops() const { return stops_; }
    /** Why the program last stopped: "breakpoint", "step", "pause", "cursor" (Run to Cursor), "goto" (Set Next
     * Statement), ... */
    const std::string& stopReason() const { return stopReason_; }

    /** A session started: clear the console */
    std::function<void()> onStart;
    /** A line for the console; [tone] is "", "note", "error", "echo" (what was typed) or "success" */
    std::function<void(const std::string& line, const std::string& tone)> onLine;
    std::function<void()> onChange;
    std::function<void(const std::string&)> onMessage;
    /** The program stopped, or another frame was chosen: show its place */
    std::function<void()> onLocation;
    /** The adapter said something about breakpoints (verified, or moved) */
    std::function<void()> onBreakpoints;
    /** No debugger was found: [text] says so, and what to install (and whether one can be downloaded) */
    std::function<void(const std::string& text)> onMissing;
    /** A download ended: [ok], or [error] says why (empty when cancelled) */
    std::function<void(bool ok, const std::string& error)> onDownloaded;

private:
    void launch();
    /** Starts the adapter in [dir] and initializes it; [then] sends launch or attach. False if it didn't start */
    /** Starts a session with [adapter], launching with [launch]; [shown] is the command line the console shows */
    bool begin(const RunConfiguration& config, const std::filesystem::path& projectRoot, DebugAdapter adapter,
               nlohmann::json launch, const std::string& adapterName, const std::string& shown);
    bool startAdapter(const std::filesystem::path& dir, std::function<void()> then);
    void event(const std::string& name, const DapClient::Json& body);
    void configure();
    void sendBreakpoints(const std::filesystem::path& file);
    void sendFunctionBreakpoints();
    void sendExceptionBreakpoints();
    /** A session runs and has been configured: breakpoints changed now are sent at once */
    bool configured() const;
    void stopped(int thread, const std::string& reason);
    void readFrames();
    void readScopes();
    void readVariables(int reference, const std::string& path);
    void readWatches();
    void readWatch(std::size_t index);
    /** The session ended: [why] for the console, an error unless [note] */
    void ended(const std::string& why, bool note = false);
    void output(const std::string& text, const std::string& category);
    void line(const std::string& text, const std::string& tone = {});
    void changed();
    /** Handlers for a request that run [then] on the UI thread, if this session (and, with [atStop], this stop) is
     * still the one going */
    DapClient::ResultHandler then(std::function<void(const DapClient::Json&)> work, bool atStop = false);
    DapClient::ErrorHandler orElse(std::function<void(const std::string&)> work, bool atStop = false);
    void post(std::function<void()> work, bool atStop = false);
    void step(const char* command);

    tmui::App& app_;
    Builds& builds_;
    Runs& runs_;
    Settings& settings_;
    Breakpoints& breakpoints_;
    State state_ = State::Idle;
    std::string current_;
    /** What the adapter is called in the console ("java-debug", "kotlin-lsp") when it's one listening on a port */
    std::string adapterName_ = "java-debug";
    std::filesystem::path root_;
    DebugToolchain toolchain_ = DebugToolchain::Gcc;
    /** No adapter: tells onMissing (or onMessage) why, and what to do */
    void missing(DebugToolchain toolchain);
    std::thread downloadThread_;
    std::shared_ptr<std::atomic<bool>> downloadCancel_;
    std::string downloadProgress_;
    DebugAdapter adapter_;
    RunConfiguration config_;
    std::unique_ptr<DapClient> client_;
    // An ended session's adapter, until it answers disconnect
    std::unique_ptr<DapClient> dying_;
    // Breakpoint ids from setBreakpoints, for the adapter's breakpoint events: file and line
    std::unordered_map<int, std::pair<std::filesystem::path, int>> breakpointIds_;
    // The same for function breakpoints (their names), and the exception breakpoints' ids, to tell their stops
    std::unordered_map<int, std::string> functionIds_;
    std::set<int> exceptionIds_;
    bool haveExitCode_ = false;
    bool attached_ = false;
    // Attached, and the stop that attaching makes hasn't come yet
    bool attaching_ = false;
    // Run to Cursor's breakpoint, until the next stop: its file and line (from 0), and the adapter's id for it
    bool cursorSet_ = false;
    std::filesystem::path cursorFile_;
    int cursorLine_ = 0;
    int cursorId_ = -1;
    // Set Next Statement through gdb's jump: the next stop is where it went
    bool jumping_ = false;
    DapClient::Json capabilities_ = DapClient::Json::object();
    bool configured_ = false;
    // Each session's posts carry its generation, so a late one from an earlier session is dropped
    int generation_ = 0;

    std::vector<Thread> threads_;
    int thread_ = 0;
    std::vector<Frame> frames_;
    int frame_ = -1;
    std::string stopReason_;
    // The chosen frame's scopes, and the children read for each reference
    std::vector<Variable> scopes_;
    std::unordered_map<int, std::vector<Variable>> children_;
    // References asked for and not answered yet
    std::set<int> loading_;
    // Rows open, by path; scopes open by default unless closed
    std::set<std::string> expanded_;
    std::set<std::string> collapsedScopes_;
    std::vector<std::string> watches_;
    // Each watch's value at this stop, by index; an empty name until it's read
    std::vector<Variable> watchValues_;

    std::string console_;
    std::string partial_;
    int exitCode_ = 0;
    int sessions_ = 0;
    int stops_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
