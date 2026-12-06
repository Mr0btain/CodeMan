# Phase 5: Debugger

Status: **done**. All five parts are done.

- **Part 1: a first debug session.** A DAP client, gdb's DAP mode and lldb-dap, Debug from a run configuration,
  line breakpoints in the gutter, the execution point, stepping, and a Debug window with frames, a lazy variables
  tree and the debugger's console.
- **Part 2: more breakpoints.** Conditions, hit counts and logpoints; function and exception breakpoints; turning one
  off; a list of them all.
- **Part 3: looking at values.** Watches, Evaluate Expression, values inline in the editor and on hover, and setting a
  variable.
- **Part 4: getting places.** Run to Cursor, Set Next Statement, threads to switch between, and attaching to a
  running process.
- **Part 5: the adapter per toolchain.** The adapter chosen by what compiled the program, CodeLLDB downloaded when
  there's no debugger, and the Windows question (code MSVC builds) decided.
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

## More breakpoints (part 2)

![The Breakpoints view](phase5/breakpoints.png)

- **What a line breakpoint can say** (`LineBreakpoint`), set in its dialog: a right click on a line number, or **Edit
  Breakpoint** (Ctrl+Shift+F8) at the caret. On a line without one, the dialog adds one.
  - **Condition**: stops only when the expression is true, in the program's language (`i == 3`).
  - **Hit count**: stops at that hit and after it; 3 lets two go by. With a condition, only the hits where it's true
    count.
  - **Log message**: a logpoint. It logs to the console instead of stopping, with `{expressions}` replaced by their
    values (`area of {p.x}`).
  - **Enabled**: one turned off stays where it is, and the debugger isn't told about it. **Enable or Disable
    Breakpoint** at the caret does the same.

  ![Editing a breakpoint](phase5/breakpoint-dialog.png)
- **In the gutter**:
  - A logpoint is a diamond.
  - A breakpoint with a condition or a hit count has a bar across its dot.
  - One turned off is grey, and its line has no red background.
  - While a session runs, one the debugger couldn't place is still hollow.
- **Function breakpoints** (`FunctionBreakpoint`): **Add Function Breakpoint…** (the Run menu, and the Breakpoints
  view) asks for a name (`area`, `Shape::area`), with a condition and a hit count. They stop in every function of
  that name, each overload, even without its source. They're sent with `setFunctionBreakpoints` when the adapter can.
- **C++ exceptions**:
  - *When thrown* and *When caught* are switched on in the Breakpoints view. They're sent as the adapter's own
    filters: gdb's `throw` and `rethrow`, or `catch`; lldb-dap's `cpp_throw` or `cpp_catch`.
  - A throw stops in the runtime (`__cxa_throw`), which has no source, so the first frame with a source is shown:
    the `throw`.
- **Which one stopped it**: gdb says `breakpoint` for every kind, so the stop's `hitBreakpointIds` are matched with the
  ids each request answered. The status then says "Paused at an exception", or names a function breakpoint.
- **The Breakpoints view**, the Debug window's third (**View Breakpoints** in the Run menu):
  - The rows are grouped under Lines (by file and line, with their folder), Functions and C++ exceptions.
  - Each row has a box to turn it on or off, what it says (`if i >= 1 · from hit 2`, `logs "…"`), and, while a
    session runs, why the debugger couldn't place it.
  - Clicking a line breakpoint shows its line. Double-clicking a row, or its pencil, edits it. Its cross removes it.
  - **Remove All** (also in the Run menu) removes the line and function breakpoints. The exception switches stay as
    they are.
- **Changes during a session**, of any kind, are sent at once. A breakpoint removed while the program is paused
  doesn't stop it again.
- **Logpoint lines**: gdb sends each logpoint line without a line break. The debugger's own messages (the `console`
  category) are now taken whole, so logpoint lines don't run together.
- **The session file** keeps all of it: `breakpoints` is now `{lines, functions, exceptions}`. The plain list of line
  breakpoints that part 1 saved is still read.

## Looking at values (part 3)

![Values in the editor, and watches](phase5/values.png)

- **Watches**:
  - The field above the variables tree adds one: an expression, Enter adds it. **Add to Watches** (the Run menu) adds
    the selection, or the expression at the caret.
  - They're shown first in the tree, under Watches, and evaluated in the chosen frame at each stop and when another
    frame is chosen.
  - One with members opens like a variable, and stays open from stop to stop.
  - One that can't be evaluated shows why, in red ("No symbol "no_such_name" in current context.").
  - A cross removes one; double-clicking one changes its expression.
  - They're the project's, kept in its session, and shown (without values) when nothing is paused.
- **Evaluate Expression** (Alt+F8, while paused):
  - A dialog that evaluates an expression in the chosen frame: the value and its type, or why not. It starts with
    the selection or the expression at the caret, already evaluated.
  - Enter or **Evaluate** runs it again; **Add to Watches** keeps it.

  ![Evaluate Expression](phase5/evaluate.png)
- **Values in the editor** (`debugger.inlineValues`, on by default):
  - While paused, the chosen frame's variables are shown at the ends of the lines that use them: `a = 0, p = {…}`,
    in the order they come.
  - Only the lines from the function's own first line down to the one stopped at are shown. That first line is the
    last one at the left edge with a parenthesis.
  - A name after `.` or `->` is a member, not the variable, and names in comments and strings don't count.
  - Long values are cut short. A struct shows its members if they've been read (opened in the tree), `{…}` if not.
  - gdb shows a reference by its address (`@0x7ffe…`): the editor shows what it refers to instead.
  - Any edit takes the values away, as they may no longer be true. So does going on.
- **Hover** while paused shows the value of the expression under the mouse, from the debugger:
  - On `y` in `p.y`, it's `p.y = 2`, with its type.
  - What the debugger can't evaluate (a type, a function, a keyword) gets the language server's hover, as before.
- **Setting a value**:
  - Double-clicking a variable asks for a new value: an expression, in the program's language.
  - It's sent with `setVariable`. Everything shown is then read again, as other values may have changed with it.

## Getting places (part 4)

![Set Next Statement: back to an earlier line](phase5/next-statement.png)

- **Run to Cursor** (Alt+F9, the Run menu, while paused) goes on to the caret's line:
  - It's a breakpoint on that line, sent with the file's own breakpoints, and taken away at the next stop, wherever
    that is. Breakpoints on the way still stop the program.
  - A line with a breakpoint of its own just resumes. Nothing shows in the gutter or the Breakpoints view.
  - The status says "Paused at the cursor".
- **Set Next Statement** (the Run menu, while paused) makes the caret's line the next to run, without running what's
  between: back to run a line again, or past one to skip it.
  - It moves the top frame of the chosen thread, in its own file. With a caller's frame chosen, or the caret in
    another file, it says why not.
  - With an adapter that has `gotoTargets` and `goto`, those. gdb's DAP mode has neither, so CodeMan sends gdb's
    `tbreak` and `jump` to the line, in its explicit form (`-source "…" -line N`). The jump stops at once, at the
    temporary breakpoint, and the status says "Paused at the new execution point".
- **Threads**: when the program has more than one, a choice of them shows above the frames ("Thread 2 (demo)").
  Choosing one reads its frames, and stepping then acts on it. Answers for the thread chosen before are dropped.

  ![Choosing another thread](phase5/threads.png)
- **Attach to Process…** (Ctrl+Alt+F5, the Run menu) debugs a program that's already running:
  - A popup lists your own processes, newest first, by name and id, with their command lines. The project's own
    programs (its targets' executables) come first. Typing filters by name, id or command line.
  - The adapter starts with `attach` and the process id, and the executable when it's known, so gdb reads its symbols
    and places the breakpoints at once.
  - Attaching stops the program (gdb's stop says `attach`): CodeMan sends it on its way, as CLion does. Breakpoints,
    stepping, values and the rest then work as for a launched program.
  - **Stop** detaches (`disconnect` without `terminateDebuggee`): the program goes on running.
  - The status says "Running, attached to demo (4242). Stop detaches."
  - The list comes from `/proc` on Linux, libproc on macOS, and a Toolhelp snapshot on Windows.
  - On Linux, when the attach is refused and Yama's `ptrace_scope` is 1 or more, the console says so, with what to
    change.

  ![Attach to Process](phase5/attach.png)

## The adapter per toolchain (part 5)

- **Three adapters.** gdb's DAP mode, lldb-dap, and now CodeLLDB's `codelldb` (MIT; its own DAP adapter over LLDB,
  which it ships beside it). debugger.adapter takes `gdb`, `lldb-dap` or `codelldb`; debugger.path still wins, its
  program's name saying which kind it is.
- **Chosen by what compiled the program**, from the project's toolchain (`adapterOrder`):

  | Built by | Tried in order |
  |---|---|
  | GCC, MinGW | gdb, lldb-dap, CodeLLDB |
  | Clang | lldb-dap, CodeLLDB, gdb |
  | MSVC | lldb-dap, CodeLLDB. Never gdb: it can't read PDBs |
  | anything, on macOS | lldb-dap, CodeLLDB. gdb doesn't run on Apple silicon, and needs signing elsewhere |

  With no toolchain chosen, it's the system's compiler: GCC, or Clang on macOS.
- **Where each is looked for**:
  - gdb: PATH. Not guessed in `C:/msys64`: any user can create folders at the root of `C:`, so a gdb found there
    could have been planted by another account. MSYS2's gdb works from PATH or debugger.path.
  - lldb-dap: PATH (also `lldb-dap-19` and the like, and the old `lldb-vscode`), then where LLVM, Xcode and Homebrew
    put it: `/usr/lib/llvm-*/bin`, the Command Line Tools and Xcode (which ship lldb-dap since Xcode 16),
    `C:/Program Files/LLVM/bin`.
  - CodeLLDB: CodeMan's download, then VS Code's CodeLLDB extension (`~/.vscode/extensions/vadimcn.vscode-lldb-*`).
- **Downloading CodeLLDB.** There's no lldb-dap to download on its own: LLVM publishes only whole toolchains, 250 MB
  to 2 GB, as tar.xz or tar.zst. CodeLLDB's per-platform packages are zips of 45 to 56 MB.
  - The cpp pack names it in a new `debugAdapters` section, pinned to 1.12.3, with the SHA-256s GitHub gives:
    Linux x86_64 and arm64, macOS x86_64 and arm64, Windows x86_64. Windows on ARM has no build, so nothing is offered
    there.
  - **Download Debugger** (the Run menu) fetches it with the same installer as clangd: curl, the checksum, then the
    zip unpacked beside its folder and moved into `<data folder>/servers/codelldb/1.12.3`. **Cancel Debugger
    Download** stops it, leaving nothing behind. The status bar shows the percentage.
  - When Debug or Attach finds no debugger, the message says what to install for that toolchain, and has a
    **Download** button. Once the download is done, what was asked for starts.
- **Speaking to CodeLLDB.**
  - It's started with `--liblldb` and the library it ships (`lldb/lib/liblldb.so`, `.dylib`, or
    `lldb/bin/liblldb.dll`), and talks DAP on stdio.
  - Launch takes the environment as an object, and `"console": "internalConsole"` (with the older
    `"terminal": "console"`), so the program's output comes as output events.
  - A hit count is sent as `>= N`. Exceptions use `cpp_throw` and `cpp_catch`, as lldb-dap's do.
  - Set Next Statement goes through its `gotoTargets` and `goto`.
- **MSVC-built code** (the plan's open question 2) is debugged with LLDB, which reads PDBs with its own reader:
  lldb-dap from the LLVM installer, or CodeLLDB. Microsoft's adapter (`vsdbg`) is licensed only for Microsoft's
  products. LLDB has no `.natvis` support, so standard library types show their insides rather than their elements.
  Not tried on Windows yet.

## Self-test (179 of 179 pass)

The Phase 4 checks pass. These are new in part 5:

- Download Debugger offers CodeLLDB 1.12.3, which isn't downloaded yet; Cancel isn't on offer.
- With no adapter set, code GCC built gets gdb, and code MSVC built never does.
- With `codelldb` asked for and not there, Debug doesn't start; the message says so and offers the download.

These are new in part 4:

- Paused with two threads, the choice of them shows. Choosing the other shows its frames (not `main`), and choosing
  the first again shows `main` again.
- Run to Cursor stops at the caret's line, two calls on, and leaves no breakpoint there.
- Set Next Statement moves back to `work(1)`'s line without running anything; stepping from there runs it again, and
  the program prints a total with `work(1)` counted twice.
- Attach to Process lists the project's program first.
- Attaching (to the program started with an argument that makes it wait) leaves it running. A breakpoint set then
  stops it in `work()`. Stop detaches, and the program is still running after.

These are new in part 3:

- Watches are added, and the session keeps them.
- At the stop, the watches are evaluated above the scopes, and one that can't be says why.
- The frame's values show at the ends of their lines.
- Hover shows `p.y = 2` from the debugger.
- Evaluate Expression evaluates what's at the caret.
- Setting `a` to 41 changes it in the program: the total comes out 61, not 20. The values leave the editor when the
  program goes on.
- Watches can be removed.

These are new in part 2, and run when cmake and gdb are installed:

- Remove All Breakpoints empties the gutter.
- Edit Breakpoint adds one with a condition and a hit count, drawn with a bar, and the session keeps it.
- A log message makes a logpoint, drawn as a diamond.
- Add Function Breakpoint adds one, and shows the Breakpoints view.
- The list has every breakpoint and the exception switches. One turned off is grey in the gutter.
- Debugging stops at the conditional breakpoint's hit: `i` is 2, after two logpoint lines.
- A breakpoint removed while paused doesn't stop again. The function breakpoint stops in `check()` when `i` is 1.
- A thrown exception stops the program, shown at the `throw`.
- A breakpoint turned off doesn't stop, and the logpoint logged on every call.

Part 1's checks, which run when cmake and gdb are installed:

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

The unit tests cover:

- Breakpoints:
  - toggling, order, moving with edits, and what the adapter verified;
  - conditions, logpoints, function breakpoints and the exception switches;
  - the session file, in both its forms.
- The expression under the mouse (members, comments, strings, numbers), and the values at the ends of lines.
- The request arguments for each adapter, the exception filters for each, finding an adapter, and launch and attach
  arguments. gdb's explicit locations, with quotes and spaces in the path.
- The process list: none of them CodeMan itself, newest first.
- The adapter order for each toolchain; CodeLLDB's kind, command (with `--liblldb`), launch arguments and hit counts;
  a downloaded CodeLLDB found when asked for, and MSVC never given gdb.
- A pack's `debugAdapters`: parsed, an http URL refused, the download installed and found where it went.
- The cpp pack offers CodeLLDB 1.12.3 for this platform.
- Two sessions with the real gdb, when it's installed:
  - initialize, launch, a breakpoint, the stack, an evaluation and a failing one, continue, the exit code and
    `terminated`;
  - a logpoint, a hit count, a function breakpoint with a condition, and a C++ throw;
  - a `tbreak` and `jump` back to an earlier line, which runs again;
  - attaching to a running program by its id, and detaching from it.
- A session with the real CodeLLDB, when `CODEMAN_CODELLDB` names its adapter: a hit count stopping at the third
  call, an evaluation, `gotoTargets`, the program's output in the console, and the exit code. Run with CodeLLDB 1.12.3
  on Linux arm64.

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
5. **gdb's hit count is an ignore count.** gdb's DAP mode makes `hitCondition` the breakpoint's ignore count, so "3"
   lets three hits go by and stops at the fourth. lldb-dap's source ignores one fewer, so "3" stops at the third
   (not tried here: lldb-dap isn't installed). CodeMan's
   hit count means "stop at this hit": gdb is sent one less, and "1" isn't sent at all.
6. **A logpoint line has no line break.** gdb sends each logpoint line as `console` output without a line break.
   Joining output into lines, as the program's output needs, ran them together.
7. **gdb reports a breakpoint stop for every kind.** Function, exception and line breakpoints all stop with
   `reason: "breakpoint"`. Telling them apart needs the ids from each request's answer.
8. **gdb shows a reference by its address.** A `const Point&` argument's value is `@0x7fffffffec00`, and a
   reference to an `int` is `@0x7ffe…: 5`. Next to the code, CodeMan shows what's referred to instead.
9. **gdb's DAP mode can't move the execution point.** gdb 17 has no `gotoTargets` or `goto`. Its own `jump`, sent as
   a console command, works: with a `tbreak` on the same line first, it stops there at once, as a breakpoint stop
   with the temporary breakpoint's id, and gdb then reports that breakpoint removed. Before the first `stackTrace`, a
   console command with a `frameId` fails ("list index out of range"); CodeMan always has the stack by then.
10. **Attaching stops the program.** gdb's `attach` stops it, with the reason `attach`, after `configurationDone`.
    `disconnect` with `terminateDebuggee: false` detaches and leaves it running.
11. **Linux may refuse to attach.** With Yama's `ptrace_scope` at 1 (Ubuntu's default), a debugger may attach only to
    its own children. A program can allow any debugger with `prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY)`, which is what
    the tests' programs do.
12. **There's no small lldb-dap.** LLVM's releases have only whole toolchains (250 MB to 2 GB, tar.xz or tar.zst).
    CodeLLDB packages LLDB with its own adapter as a 45 to 56 MB zip per platform, which the clangd installer already
    handles. It talks DAP on stdio when given no port, and passed the same kind of session test as gdb on its first
    run.
