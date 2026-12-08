# Phase 8: Extensions v2 and the SDK

Status: **in progress**. Part 1 is done.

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
  - `host.execute-command(id) -> bool`: runs any command, as a menu would. For now that's every command; part 3
    puts it behind a permission;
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
  - **a cap on its log**: 1,000 lines from one call, then a note that the rest were dropped.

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

## Self-test (255 of 255 pass)

On this machine (Linux arm64), without JDT LS, Gradle or kotlin-lsp set up, so their checks were skipped. The
self-test loads the test extension as a pack from a folder and checks that it starts and adds its command, that it
can't replace a command that isn't its own, that running the command shows its message as a notification, that its log
is in the Extensions window, that a call that never returns stops it with the reason while the app carries on, and
that Restart Extensions starts it again.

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
