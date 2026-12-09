# Phase 8: Extensions v2 and the SDK

Status: **done**. All six parts are in.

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

## Permissions, servers and debug adapters (part 3)

What an extension can do beyond its sandbox, it asks for in its manifest, and the user decides, once:

```json
"permissions": ["process", "network"]
```

| Permission | What it allows |
| --- | --- |
| `files` | Read and write any file the user can, not only the project's, and the files the build and git act on |
| `process` | Run programs (`process.run`), and start language servers and debug adapters (`servers`) |
| `network` | HTTP requests (`network.fetch`) |
| `commands` | Run any of CodeMan's commands, not only its own and the harmless ones |

- **Asked before it starts.** An extension that asks for a permission the user hasn't answered doesn't start until
  they have: a dialog says what each permission allows, in plain words (`process`: "A program can do anything you
  can"), with Allow and Don't Allow. One dialog at a time, so several new extensions queue. Don't Allow starts it
  without them; closing the dialog without an answer starts it without them this time, and asks again next time.
  An update that asks for something new asks about only that.
- **Kept in the user's own settings** (`extensions.permissions`, `{"hello": {"process": true}}`), and read from
  there only: a project's `.codeman/settings.json` comes with whatever was cloned, and could otherwise grant an
  extension anything. The self-test checks that one that tries doesn't.
- **Changed with Extension Permissions** (Tools menu, and Find Action): every permission an extension asked for,
  allowed, not, or not asked yet. Choosing one turns it the other way and starts the extension again with it.
- **Checked by the host, on every call.** A call without the permission returns an error that says which one is
  missing and that it goes in the manifest; it doesn't trap. A permission taken away from a running extension is
  refused from its next call. `host.granted()` says what it has. Only what the manifest asks for can be granted.
- **`process.run`** runs a program to its end, with optional input on its stdin and its stdout and stderr together
  (16 MB kept, the rest dropped and `truncated` set; bytes that aren't UTF-8 replaced). A program with a folder in its
  name but not absolute (`bin/zls`) is in the extension's own folder, so it can ship one. It runs in a process group
  and session of its own, so it can't wait on CodeMan's terminal, and stopping the extension kills it and what it
  started. The wait, however long, doesn't count toward the 2 s limit.
- **`network.fetch`** makes an HTTP request with curl, as CodeMan's downloads do: a method, a URL, headers and a body,
  following redirects, for up to two minutes. Only http and https, redirects too: `file://` would read files the
  network permission doesn't cover. curl reads no `.curlrc` (`-q`), doesn't treat brackets in the URL as a pattern,
  and gets headers only as `Name: value` with a token for a name (no `@file`), so nothing in a request can become one
  of its options. Any answer is a response, a 404 too; no answer is an error.
- **`servers.register-language-server`**: a server for some languages, with its command, initialization options and
  settings. It's added after the packs' servers, so it serves those languages' files in their place: the pack's
  server lets go of them and they open in the new one at once. It's an ordinary server from then on (the status
  bar, restarts, `lsp.<id>.enabled`). When the extension stops, for whatever reason, its servers go, and the packs'
  serve the files again.
- **`servers.register-debug-adapter`** and **`start-debugging`**: an adapter that speaks DAP on stdio, and a session
  with it, the extension giving the launch request's arguments (it knows what its adapter takes). The session is an
  ordinary one in the Debug window: breakpoints, stepping, variables, the console. Starting one needs a project open.

## Tool windows (part 4)

An extension declares its tool windows in its manifest (`"toolWindows"`: an id, a title, a kit icon or an SVG of its
own, and a side), so they're on the bars, with a command each and their place in the saved layout, before it
starts. It fills them with `window.set-panel(id, markup, data)` and `update-panel(id, data)`, and hears what the user
does through a new export, `on-panel-event(panel, name, value)`. The SDK's [panels.md](../sdk/panels.md) is the
reference.

- **The markup isn't RML.** The plan said RML and a data model. But RML would give an extension the whole
  document: positioned anywhere (over a permission dialog, with one of its own), styled any way, and loading files
  through `<img>`, `<link>` and templates. And the kit's components are C++ (a `tmui::TextField` has its events and
  state), so RML tags wouldn't be them anyway. So it's a vocabulary of CodeMan's own: `column` and `row` for layout,
  `text`, `button`, `field`, `checkbox`, `switch`, `dropdown`, `item` (a list row), `notice`, `badge`, `progress`,
  `separator`, `empty`, and `for` and `if`. Each element is a kit component, made with the kit's C++ API, inside the
  window. Icons are the kit's, by name only, so an attribute can't name a file.
- **The data model is JSON**, and the markup has `{{path}}` in text and attributes, `<for each="x in path">` (with
  `index`) and `<if test>`/`<if not>`. No expressions: what to show is the extension's to work out.
- **Parsed on the extension's thread** (`ext/PanelMarkup`, with no UI in it, unit-tested on its own): an unknown
  element or attribute, text where there can't be any, or a tag that doesn't close is an error naming the line, and
  the window keeps what it had. Rendering (filling in, unrolling loops) gives the app a tree with nothing left to
  work out, which `ExtensionPanel` makes into components. Limits: 256 KB of markup, 4 MB of data, 32 deep, 5,000
  elements.
- **Events** are the elements' `on-click`, `on-change`, `on-submit` and `on-action`, with a value (a button's or a
  row's `value`, the field's text, `true`/`false`), and `shown` and `hidden` for the window, so an extension can
  fill it only once it's seen. A field's typing while the extension is busy is merged, like `changed` events, into
  one with the latest text; clicks are each one.
- **A new render keeps typing.** Each `update-panel` makes the components again; the field that has the focus gets
  it back, with what's typed in it, unless the extension's data changed that field's value.
- **While it isn't running**, its windows say so: starting, stopped (and why), or turned off in the settings.

## The extension manager (part 5)

The Extensions window has two views: **Installed**, the packs in `<data>/extensions` and the built-in ones, and
**Log**, what it had before. Each pack is a row with its version, where it came from, a badge (Code, Off, Restart,
Problem) and a menu: Turn Off/On, Update, Permissions, Show Log, Remove. Under it, what's wrong: what the registry
said loading it, why it stopped, or that its manifest can't be read (it's listed anyway, and can be removed).

- **Installing is two steps** (`ext/Installer`, with no UI, unit-tested on its own). `stage()` copies the pack into
  a hidden folder beside the others (`.staging-<random>`, which the registry skips) on a thread of its own, and checks
  its manifest without loading anything from it: no grammar library is opened, no server started. Then the user sees
  what it is, where it's from, what it'll ask to do, and what it brings that runs outside the sandbox (grammar
  libraries, language servers, debug adapters), and chooses. `commit()` moves the one installed aside, the new one
  in, and records where it came from in `.codeman-origin.json`; anything left by a crash or a locked file goes at the
  next start (`cleanUp()`).
- **From a folder**, copied file by file, without its `.git`; **from a `.cmx` archive**, a zip, through the zip code
  language servers are downloaded with, which already refused names outside the folder and links, and now has limits
  too (the size each entry says, and what it really writes); **from git**, `git clone --depth 1
  --no-recurse-submodules` with only https and ssh allowed (`protocol.allow=never`), no prompts
  (`GIT_TERMINAL_PROMPT=0`, ssh in batch mode), links checked out as files, no hooks or templates, five minutes at
  most, and cancellable. The pack can be at the top or in the one folder there. Links, more than 20,000 files or
  512 MB, an id that can't be a folder's name, a `main` that isn't there, or a permission there isn't are refused,
  and leave nothing.
- **Live where it can be.** A code extension is loaded (`PackRegistry::addPackFolder`), its commands and windows added,
  and started, at once; turned off, it stops; removed, it's forgotten (`removeCodePack`). Languages, servers and
  debug adapters can't be taken out of a running CodeMan (open editors point at them), so a pack with them waits for
  a restart, which the list says ("Restart CodeMan to finish: ..."). The same goes for a removed code extension's
  commands and windows, which stay, unusable, until then.
- **Turned off** is `extensions.<id>.enabled: false` in the user's settings, never a project's: a project could
  otherwise turn on what the user turned off. A pack turned off isn't loaded at the next start.
- **Permissions follow the pack, not the id.** What the user allowed is forgotten when a pack is removed, or when one
  with its id is installed from somewhere else; Update, from the same place, keeps it.
- **Update** stages from where it came from, and asks again, saying which version it replaces. A pack put in the
  folder by hand has no origin, so it can't be updated, only replaced.

## The SDK (part 6)

`sdk/` is what someone outside needs to add to CodeMan: [GUIDE.md](../sdk/GUIDE.md), which covers writing a
language pack and a code extension, building, trying and sharing them, two templates, a sample language pack, and
the API (`wit/`, `panels.md`).

- **WebAssembly grammars.** A language's `grammar` can be `{ "wasm": "grammar/tree-sitter-x.wasm", "name": "x" }`:
  a tree-sitter grammar built to WebAssembly, one file for every platform, whose code runs in a sandbox, where a
  native grammar library runs with all of CodeMan's rights. It uses tree-sitter's own Wasm support, which runs on
  wasmtime, so tree-sitter goes from 0.25.9 to **0.27.2**, the first release written for wasmtime 48, with
  `TREE_SITTER_FEATURE_WASM` on and linked to the same wasmtime extensions use (`cmake/Dependencies.cmake`).
  `syntax/WasmGrammars` keeps one engine; languages load through one store, under a lock, and stay loaded, as a
  grammar library does. A store is for one thread at a time, so each parser gets its own. Making a store takes 2 to
  5 ms here (tree-sitter compiles its small C library into each), against 0.05 ms to parse a short file again, and
  every background parse makes a parser, so stores are kept for reuse (up to 8). Loading the Zig grammar (693 KB)
  takes 11 ms. The `.wasm` must be in the pack's folder, at most 64 MB. Without wasmtime (`-DCODEMAN_WASM=OFF`), the
  language loads without its grammar and says why.
- **What a grammar can't do**: reach memory beyond its own (tree-sitter caps it at 128 MB), or anything outside it.
  **What it still can**: run forever. tree-sitter calls a grammar's lexer and scanner directly, with no deadline,
  and an editor parses a file it opens on the UI thread, so a grammar that loops (a broken external scanner) hangs
  CodeMan, as a native one would. The wasmtime store is tree-sitter's own, out of reach of the epoch deadlines
  extensions have; a limit would mean changing tree-sitter, or parsing on a thread that can be abandoned.
- **Query errors are shown.** A pack from a folder has each kind of query compiled as it loads; one that doesn't
  compile is an error in the Extensions log, with its file, line and column and what's wrong ("b.scm:2:4: a node
  type the grammar doesn't have, at "nope) @x""), and is left out. Before, it was a line on stderr, and a broken
  highlights query meant no highlighting with no reason given. Built-in packs aren't compiled again (their tests
  compile them), so starting takes no longer.
- **The Zig sample** (`sdk/samples/zig`): Zig, a language CodeMan has nothing for, added from outside: highlighting,
  folding, Structure, indentation, and Go to Class and Symbol through the outline. The grammar is
  [tree-sitter-zig](https://github.com/tree-sitter-grammars/tree-sitter-zig) v1.1.2 built with the WASI SDK 34 and
  the flags of tree-sitter's own `build --wasm` (`build-grammar.sh`, which makes the checked-in file byte for byte),
  with its highlights and folds queries as they are, and outline and indents queries of CodeMan's own.
- **Templates** (`sdk/templates/cpp` and `rust`): the same extension in each, Word Count: the focused document's
  words in the status bar, following its changes, and a Count Words command (Tools menu, Ctrl+Alt+W) for the
  selection. Between them they use the manifest's commands, events, reading files, the status bar, messages and
  errors. The C++ one is a CMake project for the WASI SDK's toolchain that makes its bindings with wit-bindgen's
  C++ generator as it builds (C++23: `std::expected`, `std::optional`, `std::variant`); the Rust one uses the
  `wit-bindgen` crate. Each has a copy of `wit/extension.wit`, so a copy of the template builds anywhere, and a
  test checks the copies match the SDK's. `tests/extensions/build.sh` builds both templates too, and the C++ one's
  component (53 KB) is checked in, as `hello.wasm` is, for a test that runs it in the host. The Rust one is
  checked with `cargo check` here, but not built to WebAssembly: this machine's Rust has no `wasm32-wasip2`
  target, so its test is skipped (with a note) until `wordcount-rust.wasm` is built.

## Self-test (307 of 307 pass)

On this machine (Linux arm64), without JDT LS, Gradle or kotlin-lsp set up, so their checks were skipped. The
self-test loads the test extension as a pack from a folder and checks that it starts and adds its command, that it
can't replace a command that isn't its own, that running the command shows its message as a notification, that its log
is in the Extensions window, that a call that never returns stops it with the reason while the app carries on, and
that Restart Extensions starts it again.

For part 2 it declares commands in its manifest (there before it starts, with their keys), writes, reads and lists
files in the project, is refused a path outside it and the Push command, wraps the editor's selection in one undoable
edit, is refused build files and `.git` at any depth and in any case, and a link that leads nowhere, runs an editing
command only on a file it could write, is told of a save, shows a status bar item (gone when it stops), and gets the
user's choice from a quick pick, and none when it's closed.

For part 3 its manifest asks for `process`, and a project's settings try to grant it: the extension waits for the
user's answer anyway. Don't Allow starts it without the permission, and running a program is refused. Extension
Permissions then allows it, the extension starts again, and `cat` gives back what it was piped. It adds a language
server for C++, which takes the open `main.cpp` from clangd; when it stops, clangd has the file again. The unit tests
cover the rest: each call refused without its permission, a permission taken away while it runs, a program's wait not
counting toward the time limit and ending when the extension stops, `file://` refused in any case, and requests to a
local HTTP server (a 200 and a 404).

For part 4 its manifest declares a tool window, which is on the right bar with a command before it starts. Showing
it tells the extension, which fills it: a button, a field and list rows, as kit components. A click on the button
comes back as new data that shows; typing "an" in the field filters the list to Banana while the field keeps its text
and the focus; clicking the row sends its value; hiding the window tells the extension; and once it stops, the
window says it isn't running. For part 5 it installs, through the Extensions window and its dialogs, a code extension from a
folder (asked first; then started at once, listed with its version and where it came from, and without what its id
was allowed before), turns it off and on, updates it from its folder, installs a language pack from a `.cmx` archive
(the list says it needs a restart), lists a pack whose manifest can't be read and removes it, cancels an install
(nothing left), removes the extension (stopped, folder gone), and refuses a `file://` git URL in the dialog. The unit
tests cover staging, replacing a pack in a folder of another name, archives with the pack in a folder, every refusal
(links, limits, ids, a missing `main`, unknown permissions, zip bombs, the extensions folder itself, a git URL that
doesn't answer), removal by folder, and loading and forgetting code extensions while running. The unit tests parse and render the markup (bindings, loops in loops, conditions,
dropdown options, every error, the limits), and check that typing while the extension is busy reaches it once with
the latest text while clicks don't merge.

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
10. **`Process::terminate` could kill the wrong process.** It's meant for another thread while one waits, and part 3
    is the first to do that (stopping an extension that waits for a program). ThreadSanitizer found the race on
    `exited`, and behind it a worse one: a kill just after `waitpid` reaped the child goes to whatever process has
    its pid next. Now `wait()` waits with `waitid(WNOWAIT)`, which leaves the child a zombie so its pid stays its
    own, and reaps it under a lock that `terminate()` takes too.
11. **A server added again under the same id could take the old one's messages.** Its generation started from 0
    again, which the old process's late replies could match. Generations now count across all servers.
12. **WIT names can't be reused across kinds.** `permissions` as both a flags type and a function in the same
    interface is a duplicate name, so the function is `granted`.
13. **The plan's RML would have been a way to spoof the app.** See part 4: the markup is CodeMan's own elements, so
    an extension's window can only be the kit's components, inside the window.
14. **Rendering a panel could be made to take forever, or all the memory, on the UI thread.** Only elements were
    counted, so loops in loops that make none (or only conditions) were free, and `{{big}}` in 5,000 elements filled
    in a 4 MB string each time. And an index too big for a number (`xs.99999999999999999999`) threw. Now every node
    visited and every turn of a loop is a step (200,000 at most), text filled in is counted (8 MB at most), a
    dropdown's options count as elements, paths are looked up without copying, and an index that doesn't fit is
    past the end.
15. **Installing could unpack a zip bomb, or run what a pack brings, before the user said yes.** The zip code had no
    limits; now it has, on what each entry says and on what's written. And checking a staged pack doesn't load it:
    the registry would open its grammar libraries, so `stage()` reads the manifest itself.
16. **A pack replacing another with its id inherited what that one was allowed to do.** Now the answers are
    forgotten unless it comes from the same place.
17. **A project's settings could turn on an extension the user had turned off.** `enabled` is read from the user's
    settings only.
18. **A git URL with a password or token in it was written to `.codeman-origin.json` and shown.** Now an https URL
    with anything before an `@` in its host, or an ssh one with a password, is refused: git's credential helper gives
    git what it needs. And a clone's size was only checked after git finished, so a huge repository could fill the
    disk first; now a watchdog looks at the folder four times a second and stops git once it passes the limits.
19. **tree-sitter 0.25 couldn't use our wasmtime.** Its Wasm support was written for an older wasmtime: with 48's
    headers the one kind of error was function references in raw values (now a pointer, not a 32-bit index).
    tree-sitter 0.27.2 is written for 48, and nothing else in CodeMan needed changing for it.
20. **A Wasm store costs more than a parse.** Each new store compiles tree-sitter's C library into itself: 2 to 5 ms,
    for a parse of 0.05 ms, and a parser is made for every background parse, so it would have been most of the work
    on every keystroke. Stores are reused now.
21. **A broken query was invisible to the person who wrote it.** It went to stderr, and a broken highlights query
    turned the language's grammar off. With packs written outside CodeMan, that's where authors look first, so a
    folder pack's queries are compiled as it loads, and the error goes to the Extensions log with its place.
22. **A language from outside gets more than it asks for.** Zig's struct showed up in Go to Class with no code for
    it: the symbol index works from any pack's outline query. The self-test noticed (a search for `Point` found three
    instead of two), which is how this was found.
23. **A full rebuild at ninja's default parallelism froze the development machine** (8 cores, 14 GB, with a browser
    open): changing tree-sitter rebuilds nearly everything, ten compiles at once ran it out of memory, and it
    thrashed until it was restarted. Builds here use `-j4` (in CLAUDE.md).
