#pragma once

// Debugging, as data: which debug adapter runs (gdb's DAP mode, lldb-dap, or CodeLLDB's codelldb, which CodeMan can
// download), chosen by what compiled the program; what launching a program asks it; and
// the breakpoints: on lines (the gutter's, which move with their lines as the text changes), on functions, and on C++
// exceptions. Talking to the adapter is DapClient's; a session is the app's (Debugs).

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cm {

struct DebugAdapter {
    /** Java: java-debug, in JDT LS, listening on [port]. Other: a code extension's, given its launch arguments */
    enum class Kind { Gdb, LldbDap, CodeLldb, Java, Other };
    Kind kind = Kind::Gdb;
    /** "gdb", "lldb-dap" or "codelldb": the adapterID, and the value of debugger.adapter */
    std::string id;
    /** The command that starts it speaking DAP on stdio */
    std::vector<std::string> command;
    /** Or the port it already listens on (java-debug) */
    int port = 0;
};

/** What compiled the program: it decides which adapters can read its debug information */
enum class DebugToolchain { Gcc, Clang, Msvc };

/** "gdb", "lldb-dap" or "codelldb" */
std::string adapterId(DebugAdapter::Kind kind);

/**
 * The adapter's kind from its program's name: one with "codelldb" in it is CodeLLDB's, one with "lldb" lldb-dap,
 * anything else gdb
 */
DebugAdapter::Kind adapterKindOf(const std::filesystem::path& program);

/**
 * The command for [program] of [kind]: gdb gets -q -i=dap; codelldb gets --liblldb with the library CodeLLDB ships
 * beside it (../lldb/lib/liblldb.so, .dylib, or ../lldb/bin/liblldb.dll), when it's there
 */
std::vector<std::string> adapterCommand(DebugAdapter::Kind kind, const std::string& program);

/**
 * The kinds to try, in order, for code [toolchain] built, on macOS when [macos]:
 * - MSVC: lldb-dap, then CodeLLDB. They read PDBs (LLDB's own reader); gdb can't.
 * - Clang, or anything on macOS: lldb-dap, CodeLLDB, then gdb (not on macOS, where gdb doesn't run on arm64 and
 *   needs signing).
 * - GCC (and MinGW): gdb, lldb-dap, then CodeLLDB.
 */
std::vector<DebugAdapter::Kind> adapterOrder(DebugToolchain toolchain, bool macos);

/**
 * The adapter to use. [path] (debugger.path) wins when set. Otherwise [choice] (debugger.adapter: "gdb", "lldb-dap",
 * "codelldb", or empty for any) is looked for, or each of adapterOrder() in turn:
 * - gdb on PATH;
 * - lldb-dap on PATH (also versioned, lldb-dap-19, and the old lldb-vscode), then where LLVM and Xcode put it;
 * - codelldb: [downloaded] (CodeMan's copy), then VS Code's CodeLLDB extension.
 * Nothing when none is found
 */
std::optional<DebugAdapter> findDebugAdapter(const std::string& choice, const std::string& path, DebugToolchain toolchain,
                                             const std::string& downloaded = {});

/**
 * The launch request's arguments for running [program] under [kind]. CodeLLDB is told to send the program's output to
 * the console rather than ask for a terminal
 */
nlohmann::json launchArguments(DebugAdapter::Kind kind, const std::filesystem::path& program,
                               const std::vector<std::string>& args, const std::filesystem::path& cwd,
                               const std::vector<std::pair<std::string, std::string>>& environment);

/**
 * The attach request's arguments for process [pid] under [kind]. [program] is its executable, when known: gdb reads
 * its symbols from it before attaching, so breakpoints are placed at once
 */
nlohmann::json attachArguments(DebugAdapter::Kind kind, int pid, const std::filesystem::path& program);

/**
 * A place in gdb's explicit location form, for its commands (tbreak, jump): -source "file" -line N, with [line] from
 * 0. The path is written with forward slashes and quoted, so spaces and backslashes are safe
 */
std::string gdbLocation(const std::filesystem::path& file, int line);

struct LineBreakpoint {
    std::filesystem::path file;
    /** From 0 */
    int line = 0;
    bool enabled = true;
    /** Stops only when this expression is true */
    std::string condition;
    /** Stops at this hit and after: a number from 1 ("3" lets two go by) */
    std::string hitCondition;
    /** A logpoint: logs this to the console instead of stopping; {expressions} in it are replaced by their values */
    std::string logMessage;
    // What the adapter said, while a session runs: verified, or why not
    bool verified = false;
    std::string message;
    bool conditional() const { return !condition.empty() || !hitCondition.empty(); }
    bool logpoint() const { return !logMessage.empty(); }
    bool operator==(const LineBreakpoint& other) const { return file == other.file && line == other.line; }
};

/** A breakpoint on a function's name: every function of that name (each overload), wherever it is */
struct FunctionBreakpoint {
    std::string name;
    bool enabled = true;
    std::string condition;
    std::string hitCondition;
    bool verified = false;
    std::string message;
};

/**
 * The setBreakpoints (or setFunctionBreakpoints) entry for [b] under [kind]: its line (from 1) and what it says. The
 * hit count is the adapter's own: gdb takes how many hits to let go by, lldb-dap the hit to stop at, CodeLLDB ">= N"
 */
nlohmann::json breakpointArguments(const LineBreakpoint& b, DebugAdapter::Kind kind);
nlohmann::json breakpointArguments(const FunctionBreakpoint& b, DebugAdapter::Kind kind);

/**
 * The exception filters to send, of the adapter's [available] ones (initialize's exceptionBreakpointFilters): C++
 * exceptions when [thrown] (gdb's "throw" and "rethrow", lldb-dap's "cpp_throw"), and when [caught] ("catch",
 * "cpp_catch")
 */
std::vector<std::string> exceptionFilters(const nlohmann::json& available, bool thrown, bool caught);

/** A hit count is a number from 1 */
bool validHitCondition(const std::string& text);

/**
 * The expression to show the value of at byte [column] of [line]: the name there, with the names it's a member of
 * (p->next.x on x; p->next on next). Empty when there's no name there, or it's in a comment or a string. [start] gets
 * where it starts
 */
std::string expressionAt(const std::string& line, std::size_t column, std::size_t* start = nullptr);

/**
 * Values to show at the ends of lines while paused. [lines] are the text of the lines from [first] down to the one
 * the program stopped at (the last); [values] are the frame's variables, by name. Each line that names some (not as a
 * member, a comment or a string) gets "a = 1, b = 2", in the order they come. Lines above the function's own first
 * line (one at the left edge with a parenthesis) are left alone. Long values are cut short
 */
std::vector<std::pair<int, std::string>> inlineValues(const std::vector<std::string>& lines, int first,
                                                      const std::vector<std::pair<std::string, std::string>>& values);

/**
 * A project's breakpoints: on lines, in files and lines order; on functions, in the order they were added; and
 * whether C++ exceptions stop the program when thrown or caught
 */
class Breakpoints {
public:
    const std::vector<LineBreakpoint>& all() const { return all_; }
    /** The breakpoints in [file] */
    std::vector<const LineBreakpoint*> in(const std::filesystem::path& file) const;
    /** The files that have some */
    std::vector<std::filesystem::path> files() const;
    const LineBreakpoint* find(const std::filesystem::path& file, int line) const;

    /** Adds one on [line], or takes the one there away; true if it added */
    bool toggle(const std::filesystem::path& file, int line);
    /** Adds [breakpoint], or replaces what's on its line */
    void add(LineBreakpoint breakpoint);
    void remove(const std::filesystem::path& file, int line);
    /** Turns the one on [line] on or off; false if there's none */
    bool setEnabled(const std::filesystem::path& file, int line, bool enabled);
    /** No line or function breakpoints any more; the exceptions stay as they are */
    void clear()
    {
        all_.clear();
        functions_.clear();
    }

    const std::vector<FunctionBreakpoint>& functions() const { return functions_; }
    const FunctionBreakpoint* findFunction(const std::string& name) const;
    /** Adds [breakpoint], or replaces the one of its name */
    void addFunction(FunctionBreakpoint breakpoint);
    void removeFunction(const std::string& name);
    bool setFunctionEnabled(const std::string& name, bool enabled);

    bool exceptionsThrown() const { return thrown_; }
    bool exceptionsCaught() const { return caught_; }
    void setExceptions(bool thrown, bool caught)
    {
        thrown_ = thrown;
        caught_ = caught;
    }

    /** Any line or function breakpoint: Remove All applies */
    bool any() const { return !all_.empty() || !functions_.empty(); }

    /**
     * The text of [file] changed at [line], [column] (both from 0): [removed] line breaks went and [inserted] came.
     * Breakpoints below move with their lines; those on lines that went are dropped. Typing a line break at a line's
     * start moves that line's breakpoint down with it. True if any moved or went
     */
    bool textChanged(const std::filesystem::path& file, int line, int column, int removed, int inserted);

    /** What the adapter said about each of [file]'s enabled breakpoints, in the order setBreakpoints sent them */
    void setVerified(const std::filesystem::path& file, const std::vector<std::pair<bool, std::string>>& results);
    /** The same for the line breakpoint on [line], from a breakpoint event */
    void setVerified(const std::filesystem::path& file, int line, bool verified, const std::string& message);
    /** The same for the enabled function breakpoints, in order, and for the one called [name] */
    void setFunctionsVerified(const std::vector<std::pair<bool, std::string>>& results);
    void setFunctionVerified(const std::string& name, bool verified, const std::string& message);
    /** A session ended: none is verified any more */
    void clearVerified();

    /** For the session file: paths relative to [root] */
    nlohmann::json toJson(const std::filesystem::path& root) const;
    /** Reads toJson's object, and the plain list of line breakpoints that came before it */
    static Breakpoints fromJson(const nlohmann::json& json, const std::filesystem::path& root);

private:
    void sort();
    std::vector<LineBreakpoint> all_;
    std::vector<FunctionBreakpoint> functions_;
    bool thrown_ = false;
    bool caught_ = false;
};

} // namespace cm
