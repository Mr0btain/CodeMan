# Phase 5: Debugger

Status: **in progress**. Part 1 is done.

- **Part 1: a first debug session.** A DAP client, gdb's DAP mode and lldb-dap, Debug from a run configuration,
  line breakpoints in the gutter, the execution point, stepping, and a Debug window with frames, a lazy variables
  tree and the debugger's console.
- **Part 2: more breakpoints.** Conditions, hit counts and logpoints; function and exception breakpoints; turning one
  off; a list of them all.
- **Part 3: looking at values.** Watches, Evaluate Expression, values inline in the editor and on hover, and setting a
  variable.
- **Part 4: getting places.** Run to Cursor, Set Next Statement, threads to switch between, and attaching to a
  running process.
- **Part 5: the adapter per toolchain.** lldb-dap downloaded when there's no debugger, the adapter chosen per
  toolchain, and the Windows question (code MSVC builds; see the plan's open questions).
- Later: disassembly, a memory view, and core dumps.

## A first debug session (part 1)

![Paused at a breakpoint](phase5/debugger.png)

- **The client** (`src/dap/DapClient.cpp`). DAP over the adapter's stdio, with LSP's Content-Length framing:
  requests with their responses (or the adapter's error message), events, and the adapter's own requests, which
  CodeMan refuses for now (`runInTerminal`). Handlers run on its reader thread; when the adapter exits, what was
  waiting fails.
- **The adapter** (`src/dap/Debugger.cpp`):
  - `debugger.path` from the user's settings wins. Otherwise `debugger.adapter` (`gdb`, `lldb-dap`, or empty for
    either) is looked for on PATH: `lldb-dap`, its versioned names (`lldb-dap-19`) and the old `lldb-vscode`; and
    `gdb`, run as `gdb -q -i=dap` (gdb 14 or newer).
  - With no choice, lldb-dap comes first for a Clang toolchain and on macOS, gdb first otherwise.
  - A project's settings can't choose what runs.
- **Debug** (Shift+F9, the bug in the top bar, and the Run menu) debugs the chosen run configuration:
  - Files are saved. The target is built first if the configuration says so, and a failed build doesn't start.
    A project that isn't trusted is refused, as Run is.
  - The adapter starts in the program's working folder. CodeMan sends `initialize`, then `launch` with the
    executable, its arguments, folder and environment (gdb takes the environment as an object, lldb-dap as
    `NAME=value` strings). When the adapter says `initialized`, the breakpoints go, then `configurationDone`.
    gdb answers `launch` only after that.
  - Debug again ends the session and starts over.
- **Line breakpoints** (`Breakpoints`):
  - A click on a line number toggles one, and so does **Toggle Line Breakpoint** (Ctrl+F8) at the caret. **Remove All
    Breakpoints** is in the Run menu.
  - A red dot stands in for the line's number, and the line gets a faint red background. While a session runs, one
    the debugger couldn't place is hollow.
  - They move with their lines as you type: lines added or removed above move them, a line break typed at a line's
    start pushes its breakpoint down, and one whose line is deleted goes.
  - Changed while a session runs, the file's breakpoints are sent again. The adapter's word on each (verified, or
    why not) is kept by its id, for its `breakpoint` events.
  - They're kept in the project's session, relative to the project.
- **When the program stops** (a breakpoint, a step, Pause, an exception):
  - The threads and the stopped thread's frames (up to 200) are read. The first frame with a source is chosen: a
    stop inside a library without debug information shows its caller.
  - The editor opens at the place, with a blue line and an arrow in the gutter. Choosing another frame moves both.
  - The frame's scopes are read, then the first ones' variables. Registers stay closed until opened (gdb doesn't
    mark them expensive).
  - What you opened (`p`, `p.next`) opens again at the next stop, by its path of names.
  - Answers that come after the next stop or step are dropped.
- **Stepping**: **Resume** (F9), **Pause**, **Step Over** (F8), **Step Into** (F7), **Step Out** (Shift+F8), in the
  Run menu and the Debug window's header. **Stop** (Ctrl+F2) ends the program: CodeMan sends `disconnect` with
  `terminateDebuggee` and forgets the session at once. The adapter goes when it answers, or with the next session.
- **The Debug window** (Alt+5), at the bottom. Its header switches between two views:
  - **Debugger**: what the session is doing ("Paused at a breakpoint, in thread 1 (demo)."), the frames, and the
    variables tree, with a chevron on what has children, the value, and the type.
  - **Console**: the adapter's output, a line at a time: the program's stdout and stderr (red), and the debugger's
    messages. The field under it runs a debugger command in the chosen frame (`print x`, `info frame` for gdb).
  - It redraws at most once a frame.
- **The status bar** says "Debugging demo…", or "Debugging demo: paused".
- Not yet: the program's input. gdb and lldb-dap read it from where they run, and CodeMan doesn't give them a
  terminal (`runInTerminal`).

## Self-test (146 of 146 pass)

The Phase 4 checks pass. These are new, and run when cmake and gdb are installed:

- Toggle Line Breakpoint puts a dot in the gutter, and the session keeps it.
- The top bar has Debug. Debug builds, starts gdb and stops at the breakpoint; the editor shows main.cpp with the
  execution line there.
- Locals are read at once, with `p` and `r`. Opening `p` shows `x = 3` and `y`, and the window draws every row.
- Step Into goes into `area()`. Choosing the caller's frame shows where it called from. Step Out comes back to
  `main()`, and `p` is open again.
- The console runs `print p.x + p.y` in the chosen frame and shows `= 7`.
- Resume runs to the end: the program's output, "exit code 0", and no execution point.
- A breakpoint moves down a line when a line is typed above it.
- Stop ends a paused session at once.

The unit tests cover breakpoints (toggling, order, the session file, moving with edits, what the adapter verified),
finding an adapter and launch arguments for both, and a whole session with the real gdb when it's installed:
initialize, launch, a breakpoint, the stack, an evaluation and a failing one, continue, the exit code and
`terminated`.

## Findings

1. **gdb's DAP mode is good enough to start with.** gdb 17's `-i=dap` does breakpoints (with conditions, hit counts
   and logpoints), stepping, scopes and variables (with pretty printers: a `std::vector` shows its length and
   elements), and evaluation. It answers `launch` only after `configurationDone`, so the client mustn't wait for
   that answer before sending breakpoints.
2. **gdb's console takes commands, not expressions.** `evaluate` with the `repl` context runs a gdb command, so the
   console is gdb's command line, as CLion's is. Expressions come with Evaluate Expression and watches (part 3),
   through the `watch` context.
3. **gdb sends its own messages as the program's stdout.** "No source file named …" and "Breakpoint 1 … pending."
   come as `stdout` output while breakpoints wait for the program's symbols, prefixed with an emoji the code font
   doesn't have. CodeMan drops the emoji. Telling them from the program's output would need gdb to label them.
4. **Frame ids start at 0 in gdb.** Nothing may treat 0 as "no frame".
