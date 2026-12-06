#pragma once

// Debugging, as data: which debug adapter runs (gdb's DAP mode, or lldb-dap), what launching a program asks it, and
// the line breakpoints the gutter sets, which move with the lines they're on as the text changes. Talking to the
// adapter is DapClient's; a session is the app's (Debugs).

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cm {

struct DebugAdapter {
    enum class Kind { Gdb, LldbDap };
    Kind kind = Kind::Gdb;
    /** "gdb" or "lldb-dap": the adapterID, and the value of debugger.adapter */
    std::string id;
    /** The command that starts it speaking DAP on stdio */
    std::vector<std::string> command;
};

/** The adapter's kind from its program's name: one with "lldb" in it is lldb-dap, anything else gdb */
DebugAdapter::Kind adapterKindOf(const std::filesystem::path& program);

/** The command for [program] of [kind]: gdb gets -q -i=dap */
std::vector<std::string> adapterCommand(DebugAdapter::Kind kind, const std::string& program);

/**
 * The adapter to use. [path] (debugger.path) wins when set. Otherwise [choice] (debugger.adapter: "gdb", "lldb-dap",
 * or empty for either) is looked for on PATH: lldb-dap (also versioned, lldb-dap-19, and the old lldb-vscode) and
 * gdb. With no choice, [preferLldb] (a Clang toolchain, or macOS) puts lldb-dap first. Nothing when none is found
 */
std::optional<DebugAdapter> findDebugAdapter(const std::string& choice, const std::string& path, bool preferLldb);

/** The launch request's arguments for running [program] under [kind] */
nlohmann::json launchArguments(DebugAdapter::Kind kind, const std::filesystem::path& program,
                               const std::vector<std::string>& args, const std::filesystem::path& cwd,
                               const std::vector<std::pair<std::string, std::string>>& environment);

struct LineBreakpoint {
    std::filesystem::path file;
    /** From 0 */
    int line = 0;
    bool enabled = true;
    // What the adapter said, while a session runs: verified, or why not
    bool verified = false;
    std::string message;
    bool operator==(const LineBreakpoint& other) const { return file == other.file && line == other.line; }
};

/** The line breakpoints of a project, in files and lines order */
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
    void add(LineBreakpoint breakpoint);
    void remove(const std::filesystem::path& file, int line);
    void clear() { all_.clear(); }

    /**
     * The text of [file] changed at [line], [column] (both from 0): [removed] line breaks went and [inserted] came.
     * Breakpoints below move with their lines; those on lines that went are dropped. Typing a line break at a line's
     * start moves that line's breakpoint down with it. True if any moved or went
     */
    bool textChanged(const std::filesystem::path& file, int line, int column, int removed, int inserted);

    /** What the adapter said about each of [file]'s enabled breakpoints, in the order setBreakpoints sent them */
    void setVerified(const std::filesystem::path& file, const std::vector<std::pair<bool, std::string>>& results);
    /** A session ended: none is verified any more */
    void clearVerified();

    /** For the session file: paths relative to [root] */
    nlohmann::json toJson(const std::filesystem::path& root) const;
    static Breakpoints fromJson(const nlohmann::json& json, const std::filesystem::path& root);

private:
    void sort();
    std::vector<LineBreakpoint> all_;
};

} // namespace cm
