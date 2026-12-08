# Phase 8: Extensions v2 and the SDK

Status: **in progress**. Parts 1 and 2 are done.

The goal is Tier 2 from the plan: extensions with code, for what a manifest can't say. They're WebAssembly
components run in wasmtime, each in a sandbox of its own, against an API written in WIT (`sdk/wit/`). Then an
Extensions window to install and manage them, and an SDK good enough that a language we didn't plan for can be added
from outside.

- **Part 1: The runtime.** wasmtime built in, from its prebuilt C API; a first WIT world (log, messages, commands);
  packs with a `"main"` component; a sandbox per extension, with its own thread, a memory limit and a time limit
  per call; an Extensions window with their log.
- **Part 2: The host API.** Workspace and documents (read and write the project's files, open documents, make
  edits), events (opened, saved, changed, project loaded), status bar items, quick pick and input, and commands,
  menu items and keybindings declared in the manifest, so they're there before the extension starts.
- **Part 3: Permissions.** What an extension can reach beyond its own sandbox (files outside the project, running
  processes, the network, running any command) is asked for in its manifest and granted by the user, once, per
  extension. Extensions that start language servers and debug adapters.
- **Part 4: Tool windows.** An extension supplies RML markup and a data model; CodeMan renders it with kit
  components, so an extension's window looks like the rest of the app.
- **Part 5: The extension manager.** The Extensions window lists packs and extensions, with what's wrong with them;
  install from a folder, a `.cmx` archive or a git URL; enable, disable, update and remove.
- **Part 6: The SDK.** Templates for Rust and C++ extensions, a sample pack for a language we didn't plan for (Zig),
  with a WASM grammar, and documentation for writing an extension.

## The runtime (part 1)

- **wasmtime 48.0.11** (Apache-2.0 with LLVM exception), the C API from its release, pinned per platform with each
  archive's SHA-256 (`cmake/Wasmtime.cmake`): Linux and Windows on x86_64 and arm64, and macOS, where a universal
  build joins the two archives' libraries with `lipo`. So the build needs no Rust. It's linked statically: about
  20 MB in a stripped release build on Linux arm64, where the whole app was 20 MB before. `-DCODEMAN_WASM=OFF`
  builds without it; code extensions then load as packs and say this build can't run them.
- **The API** is a WIT package, `codeman:extension@0.1.0` (`sdk/wit/extension.wit`). Its `extension` world imports
  `host` and exports two functions:
  - `host.log(level, message)`: a line in the extension's log;
  - `host.show-message(level, message)`: a snackbar, kept in Notifications;
  - `host.register-command(id, title)`: a command in Find Action, whose id must start with the extension's id
    and a dot. Running it calls the extension's `run-command`. An id that's already CodeMan's, or another
    extension's, is refused (a pack whose id is `file` can't replace `file.save`);
  - `host.execute-command(id) -> bool`: runs a command, as a menu would. Since part 2, only the extension's own
    and a few that show, find, move or edit in the open editors (see part 2);
  - `activate()` and `run-command(id)`, both `result<_, string>`: an error from `activate` stops the extension,
    one from `run-command` is shown.

  Calls go through wasmtime's component model API, untyped: each host function checks the values it's given and
  traps the extension if they're wrong, instead of reading the wrong thing.
- **A pack with code** names its component in the manifest: `"main": "extension.wasm"`, a path inside the pack's
  folder. Packs in `<data folder>/extensions/` load at start, as before; those with a `main` then start as code
  extensions. A built-in pack can't have one. `extensions.<id>.enabled: false` in settings keeps one from starting.
- **A sandbox each** (`src/ext/WasmHost.cpp`, in a new `codeman-ext` library). An extension gets:
  - **its own store and instance**, so its memory is its own, and a **memory limit**: 64 MB for each linear
    memory. Growing past it fails as an out-of-memory would, so `malloc` returns null;
  - **its own thread**, with a queue of calls into it. The UI thread never waits for an extension. What an
    extension asks of CodeMan is posted to the UI thread; when it needs an answer (`execute-command`), its thread
    waits for it, and stops waiting if the extension is stopped;
  - **a time limit on each call**: 2 s, not counting time spent waiting for the UI. It's measured with wasmtime's
    epoch interruption: one thread ticks every 10 ms while any call runs (and sleeps otherwise), and a deadline
    callback on each store traps the call when its time is up, or when the extension is being stopped;
  - **WASI with nothing in it**: no files, no network, no environment or arguments. Clocks and random numbers are
    there. Its stdout and stderr go to its log, a line at a time;
  - **a cap on what it sends**: 1,000 things from one call (log and output lines, and since part 2 messages,
    commands and status items), then a note that the rest were dropped.

  A trap, or a call cut off, stops that extension, which can't be entered again after one: its commands grey out
  and the user is told why ("Hello stopped: a call ran longer than 2 s", or the trap's cause, such as "wasm trap:
  out of bounds memory access"). The whole message, with wasmtime's backtrace, is in the log. Stopping an extension
  interrupts any call within a tick.
- **The Extensions window** (bottom; View > Extensions) is the extensions' log: what started, stopped and why, their
  log lines and output, and packs that failed to load. Restart Extensions (in its header, and Find Action) loads every
  code extension's component again and starts it, for someone working on one.
- **Compiling** a component happens on the extension's thread: the test extension's 45 KB compiles in about 15 ms.
  wasmtime's compile cache isn't on yet.

### The test extension

`tests/extensions/hello/hello.c` is an extension in C, with a command for each host call and each way to fail
(running too long, trapping, a flood of log lines, a 256 MB allocation, returning an error). Its `.wasm` is checked
in, so the tests don't need the WASI SDK; `tests/extensions/build.sh` builds it again with the WASI SDK 34 (whose
clang makes a component for `wasm32-wasip2` itself) and wit-bindgen 0.64.

## The host API (part 2)

The WIT package grows three interfaces beside `host` (still `codeman:extension@0.1.0`, as nothing has been released):
`types` (positions, ranges, edits, the selection, folder entries, events), `workspace` and `window`, and the world
exports `on-event`. Paths are absolute with forward slashes; positions are lines and columns from 0, with columns in
bytes of UTF-8, as the editor keeps its text.

- **workspace**:
  - `root()`: the project's folder, if one is open.
  - `read-file(path)`: the editor's text if the file is open there, saved or not, else the file on disk.
  - `write-file(path, text)`: writes the file, making its folders. An open document is changed in its editor
    instead, as one step to undo, so nothing typed there is lost.
  - `list-dir(path)`: names, and whether each is a folder, sorted.
  - `documents()`, `current-selection()` (the focused editor's file, anchor and caret), `open(path, line)`.
  - `apply-edits(path, edits)`: edits that mustn't overlap, applied as one undo step, opening the file if it isn't
    open. A position past a line's end, or past the last line, is an error.
  - `subscribe(kinds)`: which events reach `on-event`.
- **Paths are checked by the app** against the project's folder, after following links, so a link in the project
  that leads out of it is outside it. A link that leads nowhere is refused, as there's no telling where writing
  through it would go, and so is a write to a link. Nothing is read or written with no project open.
- **What runs by itself isn't written.** In a trusted project a change to some files runs code with nobody asking:
  CMake reconfigures when a CMakeLists.txt, an included `.cmake` file or a presets file changes, a Makefile project
  runs make, the Java server re-imports Gradle and Maven builds, and git runs hooks. So extensions can't write (or
  edit) anything in a `.git`, `.codeman`, `buildSrc`, `.mvn` or `.settings` folder at any depth, nor
  `CMakeLists.txt`, `*.cmake`, CMake's presets, Makefiles and `*.mk`, `*.gradle`, `*.gradle.kts`,
  `gradle.properties`, `gradle-wrapper.properties`, `*.versions.toml`, the Gradle and Maven wrappers, `pom.xml`,
  `.factorypath`, `.classpath`, `.project`, jars and class files, nor any other file CMake watches (by identity, so
  another case or a link to it is the same file). Nor anything in a build folder (a profile's, or any folder with a
  `CMakeCache.txt`, and `CMakeFiles`, `CMakeCache.txt`, `*.ninja` and `*.make` anywhere): the cache and build files
  there run when the project next configures or builds. Names are
  compared as Windows and macOS would: in any case, without trailing dots and spaces, with any non-ASCII letter
  taken for any letter (case folding turns `ı` into `I`), and short names like `GIT~1` refused, as is a name with a
  character a file system may ignore (HFS+ drops zero-width ones, so `.g`+U+200B+`it` is `.git` there) or that
  isn't UTF-8. Changing a source
  file is still allowed: it runs only when the user builds, which is what an extension that edits code is for. Part
  3 lets the user grant more.
- **Events**: `opened`, `saved`, `changed`, `closed` (by path), and `project-opened` (the folder) and
  `project-closed`. An extension gets only the kinds it subscribed to, on its own thread, queued like its commands. A
  `changed` for a document that already has one waiting is dropped, so an extension that's busy (or slow) gets one
  per document, not one per keystroke.
- **window**:
  - `set-status(id, text, tooltip, command)`: an item in the status bar, after the message; empty text removes it.
    Clicking it runs the command, under the same rule as `execute-command`. An extension's items go when it stops.
  - `quick-pick(title, items) -> option<u32>`: the Go to File popup, with its fuzzy matching, over the items.
    Closing it (Escape, a click outside, or another popup in its place) answers none.
  - `input(title, placeholder, value) -> option<string>`: a dialog with a text field; Cancel or Escape answers none.

  Both wait for the user on the extension's thread, as long as it takes: time waiting for the app never counts
  toward the 2 s limit. A stopped extension stops waiting at once; the user's answer after that goes nowhere.
- **Commands in the manifest.** A pack with a `main` can list `"commands"`, each with an `id` (under the pack's
  id), a `title`, and optionally a `key` ("Ctrl+Alt+T") and a `menu`. They're added when the pack loads, before the
  extension has started; one run while it starts waits in its queue until it's activated. A key someone already
  has stays theirs. Menus are the menu bar's (`file`, `edit`, ..., `git`, `help`) and a new **Tools** menu, which
  has Restart Extensions and the Extensions window, and is where extension commands are meant to go.
- **What an extension may run.** `execute-command`, and status items, run the extension's own commands, and the
  `editor.`, `find.`, `navigate.`, `view.` and `edit.` commands, Save and Save All, Select in Project, and Reformat,
  Auto-Indent, completion and parameter info. An editing command (`edit.`, Reformat, Auto-Indent) acts on the
  focused editor, which could be any file, and autosave writes it: it runs only when that file is one the extension
  could write itself. Not Paste (it would put the clipboard into a file the extension can read), nor Copy or Cut
  (its text on the clipboard, for the user to paste into a terminal), and not the view commands that change
  settings or open a terminal. Nothing that builds, runs, debugs,
  changes git, downloads, trusts the project or changes settings. Part 3 lets the user grant more.
- **Limits on what's sent.** Every host call that posts to the UI counts toward the 1,000 per call. Messages and log
  lines are cut at 8 KB, titles, status text and command ids at 200 bytes, a quick pick at 10,000 items, and a line
  of output that never ends goes to the log every 8 KB rather than growing.
- **Values are checked.** Each host function reads records by field name and checks each value's kind; anything
  else traps the extension instead of being misread.

## Self-test (269 of 269 pass)

On this machine (Linux arm64), without JDT LS, Gradle or kotlin-lsp set up, so their checks were skipped. The
self-test loads the test extension as a pack from a folder and checks that it starts and adds its command, that it
can't replace a command that isn't its own, that running the command shows its message as a notification, that its log
is in the Extensions window, that a call that never returns stops it with the reason while the app carries on, and
that Restart Extensions starts it again.

For part 2 it declares commands in its manifest (there before it starts, with their keys), writes, reads and lists
files in the project, is refused a path outside it and the Push command, wraps the editor's selection in one undoable
edit, is refused build files and `.git` at any depth and in any case, and a link that leads nowhere, runs an editing
command only on a file it could write, is told of a save, shows a status bar item (gone when it stops), and gets the user's choice from a quick pick,
and none when it's closed.

## Findings

1. **wasmtime's C API is ready for components.** Version 48 can define host functions with component values
   (strings, enums, results), add WASI 0.2 to a component linker, and send WASI's stdout to a callback. That's
   everything Tier 2 needs from C++, so no Rust is needed anywhere, as the plan hoped.
2. **A trapped component can't be entered again** ("cannot enter component instance"). So a trap ends the
   extension rather than just the call: restarting it is the way back.
3. **WASI output comes from wasmtime's own threads.** The stdout callback runs on a tokio worker, not the thread
   that called into the extension, and sometimes on two of them for one extension. Found with ThreadSanitizer; the
   line buffers are locked now, and each stream holds a reference to its extension, since a write could finish
   after the store has gone.
4. **doctest's crash handlers took wasmtime's traps.** wasmtime turns a trap into a signal it catches itself;
   doctest sets its own signal handlers for each test case, after wasmtime's, so a trap in a test looked like a
   crash. The tests turn doctest's handlers off. A crash reporter (Phase 9) has to chain to wasmtime's handlers too.
5. **The compiler can drop an allocation the program doesn't use.** The test extension's first 256 MB `malloc`
   "worked" under a 64 MB limit: clang removed the `malloc` and `free` pair, as the pointer was only compared with
   null. It now writes to the memory.
6. **Returning a string to a component means giving it away.** The canonical ABI frees a returned string after the
   call (post-return), so a C extension must return a copy (`extension_string_dup`), not a pointer to a literal
   (`extension_string_set`): the first test build trapped in `free`.
7. **`execute-command` was a way out of the sandbox.** As part 1 left it, an extension could run any command: Trust
   Project, a build, Push, a terminal. Found by a security review of part 1, and fixed in part 2 (above) rather
   than waiting for permissions in part 3. The same review found that only log lines counted toward the per-call
   limit, and that a line of output with no end could grow without limit.
8. **Writing anywhere in the project isn't harmless.** A second review found what the first rule (no `.git` or
   `.codeman` at the top) missed: a nested repository's `.git`, `.GIT.` on Windows, a link that leads nowhere
   (`weakly_canonical` takes it for a new name, and writing follows it out of the project), and above all build
   files, which CMake, make and the Java server act on by themselves. And an allowed editing command could change
   whatever the focused editor had, then autosave would write it. All are closed, as above, with self-test checks.
9. **One tool-window check failed once.** "Clicking a bar button opens its window" failed in one self-test run
   and passed in the runs before and after it, with nothing changed in between. It runs before any extension code
   does.
