# CodeMan: Plan

An IDE in the spirit of IntelliJ IDEA and CLion, written in C++ on [Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp)
(RmlUi + SDL3). It starts with C and C++ and adds Java and Kotlin. Other languages and tools come in as extensions.

**C++ comes first.** Each phase is judged by how far it gets a C++/CMake developer toward using CodeMan every day.

## Goals

- A C++ developer can open a CMake project, edit it with full code intelligence, then build, run, test and debug it,
  without leaving CodeMan. That milestone is **M1, "C++ daily driver"**.
- Java and Kotlin (Gradle and Maven projects) work to the same level next: **M2**.
- Languages are added through **extensions**. The built-in C/C++, Java and Kotlin support is written as extensions
  too, so the extension API gets used from day one.
- Fast: about 1 s to start, keystroke to screen within one frame (≤ 16 ms), and smooth scrolling in files of
  1,000,000 lines.
- Same targets as the kit: Windows x64 and arm64, Linux x64 and arm64, macOS universal.
- Looks like a Tm app: kit palettes, type, components. Nothing in CodeMan picks its own colors (the kit's rules
  checker runs in CI).

Out of scope for now: remote development, collaborative editing, an AI assistant, screen readers (the kit has no
screen reader support), and a hosted extension marketplace. Extensions install from a folder or a git URL.

## The big decision: lean on protocols, don't build a JetBrains-style index

JetBrains IDEs build their own parsers, indexes and refactorings for every language. That takes hundreds of
person-years. CodeMan uses the open protocols the rest of the industry shares, the way VS Code, Zed and Helix do.
CLion itself has moved toward clangd and DAP in places.

| Layer | Standard | Gives us |
|---|---|---|
| Syntax | [tree-sitter](https://tree-sitter.github.io) grammars plus `.scm` queries | Highlighting, folding, brackets, indentation, document outline. Fast, incremental and error tolerant, so it works while a language server is still starting |
| Semantics | Language Server Protocol (LSP 3.17) | Completion, diagnostics, go to definition, references, rename, hover, signature help, code actions, inlay hints, semantic tokens, call and type hierarchy, formatting |
| Debugging | Debug Adapter Protocol (DAP) | Breakpoints, stepping, variables, watches, threads, call stacks, the debug console |
| Builds | Build-system APIs (CMake File API, Gradle, Maven) | Targets, run configurations, `compile_commands.json` for clangd |

Language support in CodeMan is mostly configuration: a grammar, some queries, a server command and a debug
adapter. That keeps extensions simple. The work that is CodeMan's own goes into the editor, the project model, the
run/debug experience and the UI, where an IDE earns its keep.

## Decisions

| Topic | Decision | Why |
|---|---|---|
| UI | Tm-UI-Kit-Cpp (RmlUi 6.3, SDL3, DX12 or GL3) | It's ours. Theming, overlays, focus and IME already work |
| Code editor | A custom RmlUi element, `cm-editor`, that draws its own glyphs (see below) | RmlUi's `<textarea>` and text elements are built for forms, not for 1M-line files, multiple cursors or per-token color |
| Text buffer | Piece tree with a line index (the VS Code design), UTF-8 inside | Cheap edits and undo in big files, quick line lookup, snapshots for background threads |
| Syntax | tree-sitter, MIT, a C library, always parsing on a worker thread | Incremental parsing; grammars exist for C, C++, Java, Kotlin, CMake and about 300 more. Its reparse costs about 60 ms on a 1M-line file, too slow for the UI thread (Phase 0) |
| LSP client | Our own, on nlohmann/json (MIT), over stdio | Small and fully under our control. Negotiates UTF-8 positions where servers allow it (clangd does) |
| C/C++ server | clangd, at a pinned LLVM version, downloaded on first use or taken from the system | The best C++ server available, and what CLion uses too |
| Java server | Eclipse JDT LS (EPL, runs as its own process) | Mature; imports Gradle and Maven projects |
| Kotlin server | JetBrains' official [kotlin-lsp](https://github.com/Kotlin/kotlin-lsp) | Official, but **alpha** as of May 2026. Needs pull diagnostics (`textDocument/diagnostic`), so our client must support them. fwcd's older server is the fallback |
| Debuggers | lldb-dap (LLVM) and GDB's built-in DAP (`gdb -i=dap`, GDB 14+). java-debug for Java and Kotlin | Both C/C++ debuggers speak DAP natively now, so no bridge is needed |
| C++ build model | CMake File API (codemodel v2) plus CMake presets; plain `compile_commands.json` for anything else | The same data CLion uses. Gives targets, sources, flags and artifacts without parsing CMake ourselves |
| Terminal | libvterm (MIT) plus a PTY (`forkpty` on Unix, ConPTY on Windows) | Proven terminal emulation (Neovim uses it) |
| Version control | The `git` executable, parsing porcelain output | No libgit2 license or build cost. It behaves exactly like the user's own git |
| File watching | efsw (MIT) | inotify, FSEvents and ReadDirectoryChangesW behind one interface |
| Search | Our own multi-threaded search with PCRE2 (BSD) that respects `.gitignore` | Fast find in files, and no ripgrep process to ship |
| Downloads | The system's curl, a SHA-256 check, and miniz (MIT) for zip archives | Language servers fetched on first use, without a TLS library in the app |
| Extensions | Declarative packs now, WebAssembly code extensions later (see Extensions) | Most language support needs no code, and code extensions run sandboxed |
| Settings | JSON with comments, per user and per project (`.codeman/`) | Easy to diff and to share in a repo |
| Language and build | C++20, CMake presets, FetchContent pinned to tags, like the kit | Consistent with the kit; one `cmake --preset` builds everything |

## The editor element

This is the biggest technical risk, because RmlUi was never meant to host a code editor. The plan is a custom
element that handles its own layout and drawing:

- **Virtual rendering.** It draws only the visible lines, plus a margin. Glyph geometry is built per line through
  RmlUi's font engine (`FontEngineInterface::GenerateString`), so the text uses the kit's fonts and DPI, and is
  cached until the line or its tokens change. Monospace makes column math exact (except tabs, wide CJK and emoji,
  which are handled separately).
- **Layers**, back to front: current-line highlight, selections, search matches, text (one color run per token),
  diagnostics squiggles, carets, inlay hints, and code lens or blame. The gutter, with line numbers, fold markers,
  breakpoints and git changes, is a sibling element that scrolls with the text.
- **Input.** Its own keyboard handling, routed through a command and keymap layer, so every action can be rebound.
  IME uses RmlUi 6.3's `TextInputHandler`/`TextInputContext`, the same path the kit's text fields use, so
  composition shows inline.
- **Features**, in order: carets and selection, undo and redo (grouped by typing pause), clipboard, multiple
  cursors and column selection, find and replace (regex), go to line, soft wrap, folding (tree-sitter), auto
  indent, bracket and quote pairing, comment toggling, the sticky scope header, and a minimap (maybe, later).
- **Popups that don't take focus.** Completion, hover, signature help and quick fixes open as overlays while
  typing goes on in the editor. The kit lists this as not done yet ("menus that leave focus in the text field").
  CodeMan needs it in the kit before Phase 3.
- **Ligatures.** JetBrains Mono has them, but they need HarfBuzz. The kit uses the FreeType engine (PHASE0 finding
  8), so ligatures are off until the kit adds HarfBuzz.

## Extensions

Three tiers, each built on the one before it.

### Tier 1: declarative packs (from Phase 3)

A folder with a `codeman-extension.json` manifest and files. No code. It can add:

- **Languages:** file patterns, a tree-sitter grammar, `highlights`/`folds`/`indents`/`locals`/`outline` queries,
  comment and bracket characters, and indentation rules.
- **Language servers:** the command, its arguments, init options, settings, which languages it serves, and how to
  find or download it (with a pinned version and checksum per platform).
- **Debug adapters:** the command, plus the launch/attach configuration templates shown in Run/Debug.
- **Formatters and linters** that run as a command on a file (clang-format, ktlint, and so on).
- **Build systems:** files that mark a project as this kind (`build.gradle.kts`, `meson.build`) and the commands for
  configure, build, test and clean, with problem matchers (regexes that turn compiler output into clickable errors).
- **Themes** (kit palettes, registered through `tmui::Palettes::add`) and syntax color schemes, mapped onto
  tree-sitter capture names and LSP semantic token types.
- **Snippets, file templates, keymaps, and project templates** for the New Project dialog.

Grammars ship either as a prebuilt shared library for each platform, or as **WASM**. tree-sitter can load WASM
grammars through wasmtime, so one file works on every OS. WASM grammars are the plan for third-party packs, which
saves extension authors from building for five targets.

**C/C++, CMake, Java, Kotlin, Gradle and Maven support are first-party Tier 1 packs** that ship in the app. They
don't use any private API.

### Tier 2: code extensions in WebAssembly (Phase 8)

For behavior that configuration can't express: custom commands, actions on save, project generators, an LSP
server that needs special bootstrapping, a custom tool window, and so on. Extensions compile to WASM components
from any language (Rust, C, C++, Go, Kotlin/Wasm, AssemblyScript) and run in **wasmtime** with a host API we define
in WIT:

- Commands, menu items, keybindings, status bar items, notifications, and quick pick or input dialogs.
- Workspace access: read and write files, edit documents, and listen for events (open, save, change, project
  loaded).
- Starting processes, LSP servers and DAP adapters, behind permissions the user grants (filesystem scope, process
  spawn, network).
- Tool windows described in RML with a data model. The extension supplies markup and data, and the host renders
  them with kit components, so extension UI looks like the rest of the app.

Each extension gets its own sandbox. A crashing or looping extension can be stopped without taking down the IDE.

**Alternatives considered:** native plugins (`.so`/`.dll`): fastest, but a C++ ABI breaks between compilers, and
one bad plugin crashes the IDE. Lua (sol2): easy to embed, but limited to one language and unsandboxed by default.
An out-of-process JavaScript host like VS Code's: a heavy runtime to bundle. WASM is what Zed chose for the same
reasons.

### Tier 3: native plugins (maybe, much later)

A stable C ABI for things that WASM can't do fast enough, such as a custom renderer. Only if someone actually needs
it.

## Architecture

```
┌───────────────────────── CodeMan process ──────────────────────────┐
│ UI (Tm-UI-Kit): shell, docks, editor element, tool windows         │
│ Services: commands, keymap, settings, workspace, project model,    │
│   documents and buffers, syntax (tree-sitter), LSP/DAP clients,    │
│   tasks and processes, search, VCS, extension host (wasmtime)      │
└────────┬──────────────┬───────────────┬───────────────┬────────────┘
         │ stdio        │ stdio         │ pipes         │ PTY
   clangd, jdtls,   lldb-dap,       cmake, ninja,    shells in the
   kotlin-lsp, …    gdb -i=dap, …   gradle, git, …   terminal
```

- **Threads.** UI on the main thread. Parsing, search, LSP/DAP I/O and process pipes run on a worker pool, and hand
  results back with `tmui::App::post`. Buffers give immutable snapshots, so workers never lock the UI.
- **Libraries.** `codeman-core` has no UI dependency (buffers, project model, protocol clients, tasks), so most of
  it can be unit tested without a window. `codeman-ui` is the kit-based front end. `codeman-ext` is the extension
  host and manifest loader.
- **Everything is a command.** Menus, toolbar buttons, the command palette, keymaps and extensions all call named
  commands (`editor.action.comment`, `build.run`). That is what makes keymaps and extensions possible.

## What CodeMan needs from the kit

CodeMan builds on the kit's `v0.1.0` release. Some of what it needs is already there; the rest is generic enough to
belong in the kit rather than in CodeMan.

| Need | Kit status (v0.1.0) | Where it should live |
|---|---|---|
| Tabs, list rows, dialogs, snackbars | Done (3c) | Kit |
| Virtualized list (`TmLazyColumn`), table, `TmLogTerminal` with selectable text | Done (3d) | Kit |
| Platform services: file and folder pickers, clipboard, file drop, open URL, settings | Done (Phase 4) | Kit |
| **Popups that don't steal focus** (completion, hover) | "Not yet" in CORE.md | Kit, needed by Phase 3 |
| A text style for code (`tm-code`), a user-set editor font size, syntax colors as palette tokens | Not planned | Kit (see PHASE0.md) |
| A sanctioned theme color to RmlUi color helper, so the rules checker stops flagging conversions | Not planned | Kit (see PHASE0.md) |
| **Resizable split panes** | Not planned | Kit (generic) |
| **Virtualized tree view** (project tree, debugger variables, outline) | Not planned | Kit (generic) |
| **Tooltips**, and context menus with submenus, separators and shortcut text | Partly (menus) | Kit; the tool-window bars need tooltips (Phase 2.5) |
| Docking tool windows (side stripes, hide or show, move between sides) | Not planned | CodeMan first (Phase 2.5), the kit later if another app wants it |
| Rounded panel layout with gaps, an icon bar (`TmNavRail`-style, vertical, with groups) | Not planned | Kit: generic enough for any desktop app |
| Code-tool icons: terminal, git branch and commit, structure, problems, run, debug, database | Not in the icon set | Kit (same outline style); CodeMan ships its own until then |
| Several windows per process (detached editors and tool windows) | "One window per process for now" | Kit, after M1 |
| Overlay open/close animations | Not done | Kit, nice to have |

Glass and blur: the editor area should be a plain surface. Glass is for floating layers (completion, the command
palette, dialogs), so a large repaint never pays for blur.

## Repository layout

```
CMakeLists.txt  CMakePresets.json
cmake/                 dependencies (the kit, tree-sitter, nlohmann/json, libvterm, efsw, PCRE2, miniz, wasmtime)
src/
  core/                buffers, documents, commands, settings, workspace, tasks/processes, file watching
  syntax/              tree-sitter wrapper, query runner, highlighter, folding and indents
  lsp/                 JSON-RPC, LSP client, capability adapters
  dap/                 DAP client, debug session model
  project/             project model; cmake/ (File API, presets, CTest), gradle/, maven/, compdb/
  vcs/                 git
  search/              find in files, fuzzy matching, go-to-anything
  terminal/            libvterm and PTY
  ext/                 manifest loader, pack registry, wasmtime host (Phase 8)
  ui/                  shell, docks, editor element, tool windows, dialogs
  app/                 main(), startup, the welcome screen
extensions/            first-party packs: cpp/, cmake/, java/, kotlin/, gradle/, maven/, json/, markdown/
sdk/                   for extension authors: wit/ (the API), templates and docs (Phase 8)
assets/                RML/RCSS screens, icons beyond Feather (file-type, run, debug)
tests/                 unit tests (doctest), protocol tests against recorded sessions, UI self-tests
docs/
```

## Phases

Estimates are for one developer working full time. M1 is about 7–9 months, and the whole plan about 12–15.
Phase 2.5 was added after Phase 2, when the look got its own pass.
Phases 6 and 7 can overlap others once the foundations are in.

### Phase 0: Spike (2–3 weeks)

Status: **mostly done**. Results, numbers and what's left: [PHASE0.md](PHASE0.md). The editor element works on
RmlUi with room to spare; syntax parsing runs on a worker thread (tree-sitter's reparse is too slow for the UI
thread on big files).

Prove the risky parts before building anything.

- CMake skeleton using the kit (sibling `../Tm-UI-Kit-Cpp` checkout, or FetchContent at a pinned tag) and CI on
  the kit's five targets.
- **The editor element:** a 1,000,000-line file scrolls at 60 fps, typing latency is measured, a caret and
  selection work, and IME composition shows inline. Built on a minimal piece tree.
- tree-sitter C++ highlighting on that file, re-parsing incrementally as you type.
- Start clangd on a small CMake project and show its diagnostics as squiggles.

**Done when** all four work on Linux and Windows. **Decide:** whether the editor's per-line geometry caching is
enough, or whether it needs its own glyph atlas and draw path through the render interface.

### Phase 1: Shell and workspace (3–4 weeks)

Status: **the core is in** ([PHASE1.md](PHASE1.md)): the `codeman` app with a menu bar, the project tree, editor
tabs in up to two groups, an IntelliJ-style keymap, Go to File, Find Action, Search Everywhere, file watching, JSON
settings with a settings dialog, recent projects and session restore. Still to do: split down,
moving files by drag and drop, and a VS Code keymap. Tool-window bars, docking, file-type icons and the new look
moved to Phase 2.5.

- Main window: menu bar, toolbar, tool-window stripes, split and dock areas, editor tab groups (split right or
  down), and a status bar.
- Project tree (virtualized, with file-type icons, file watching, and new/rename/delete/move).
- Commands, keymap (an IntelliJ-like default; a VS Code keymap as an option), a command palette, and **Search
  Everywhere** (files, then symbols and actions as later phases add them).
- Settings UI over JSON settings. Recent projects and a welcome screen. Session restore (open tabs, layout).

### Phase 2: Editor core (5–7 weeks)

Status: **the core is in** ([PHASE2.md](PHASE2.md)). It has a persistent piece tree, an editing model with multiple
carets and grouped undo, IntelliJ's editing commands, soft wrap, encodings and line endings, PCRE2 find and replace,
Find in Files with a Find tool window, autosave, reload on external change with a conflict dialog, and a large-file
mode. Folding and the sticky scope header move to Phase 3, which brings tree-sitter structure.

- The full piece tree, undo and redo, encodings (UTF-8 and UTF-16 with BOM detection), line endings, and
  autosave and external-change reload.
- Everything in the editor section above, minus the language-specific parts.
- Find and replace in a file; find in files with a results tool window.
- Large-file mode: past a size limit, turn off syntax and wrap, and open read-only past a second limit.

### Phase 2.5: Workbench look and tool-window bars (2–3 weeks)

Status: **the core is in** ([PHASE2.5.md](PHASE2.5.md)). The workbench is now rounded panels on the window
background. Tool-window bars run down both edges, and windows move between them by drag or "Move to". Their layout is
saved per project. There's a `ToolWindows` registry that later phases will use, a project widget and a ☰ main menu,
a status-bar breadcrumb and progress area, `workbench.compact`, and CodeMan's own code-tool and file-type icons.
Scrolling the 1M-line file in the full workbench takes 1.42 ms a frame. Still to do: dropping a button onto a panel,
keyboard access to the bars, and a Files view in the Project window.

The workbench is functional, but it's one flat surface with hairlines between parts. This phase gives it the look of
IntelliJ's newer UI (the "Islands" theme in CLion 2025): separate rounded panels on a darker window background, and
icon bars down both sides for switching tool windows, like IntelliJ's stripes and VS Code's activity bar. It comes
before Phase 3 because Phase 3 and later phases add tool windows (Structure, Problems, Run, Debug, Terminal,
Commit). Those should arrive into a layout that already has a place for them.

**Rounded panels ("islands")**

- The window background (`--tm-background`) shows through gaps of about 6dp between panels. Each panel is a
  surface with `--tm-radius-panel` corners. The panels are the project tool window, each editor group, the bottom
  tool window and a right-hand tool window.
- The menu bar and the status bar sit on the window background, not in a panel, as in the screenshot this is
  modelled on.
- The panel with focus gets a subtle accent outline, so it's clear which one keys go to.
- The editor tab strip moves inside its panel. The selected tab becomes a rounded pill rather than an underline.
- Splitters become the gaps themselves: they're invisible, but the cursor changes over them and they can be dragged.
- All of this uses kit tokens (surfaces, radii, hairlines), so light mode and every palette follow without work.
  Corners are clipped with RmlUi 6's rounded clip masks (`overflow: hidden` with `border-radius`). The editor
  element draws through the render interface, so check that its geometry is clipped too. Otherwise the editor
  needs an inner margin that keeps it off the corners.
- Add a setting, `workbench.compact`, that turns the gaps and corners off for people who want every pixel.

**Tool-window bars**

- There's a bar of icon buttons down the left edge and another down the right, each about 40dp wide.
- Each bar has a top group and a bottom group, separated by space. A button shows or hides its tool window, and
  the button for a visible window shows as selected.
- Where a window opens:
  - Left bar, top group: the left panel (Project, Structure, Commit, Bookmarks).
  - Left bar, bottom group: the bottom panel (Find, Run, Debug, Terminal, Problems, Git log).
  - Right bar: the right panel (Notifications, Database, AI chat, and extensions' windows).
- Only one tool window per panel is visible at a time. Clicking another button in the same group swaps it in.
- Each button has a tooltip with the window's name and shortcut: Alt+1 Project, Alt+3 Find, Alt+4 Run,
  Alt+5 Debug, Alt+6 Problems, Alt+7 Structure, Alt+9 Git, Alt+F12 Terminal.
- Drag an icon to another group or bar to move that window. Right-click for "Move to", "Hide" and "Remove from
  sidebar".
- The layout, the sizes of the side panels and which windows are open are saved per project.
- A tool window registers through one API: an id, a title, an icon, its default place and a factory for its
  content. CodeMan's windows and, later, extensions' windows all use it.
- Tool windows that come from later phases show their buttons once those phases add them. Phase 2.5 ships Project,
  Find and Notifications, and placeholders aren't shown.
- Each tool window's header has a title with a dropdown for views (Project, Files, Open Files), its actions on the
  right, and a ⋮ menu with "Move to" and "Hide".

**Top bar and status bar**

- The top bar has:
  - A project widget: the name in a tinted badge, with a dropdown of recent projects.
  - A main menu, which can collapse into a ☰ button. This is a setting, and the collapsed form is the default on
    Windows and Linux, as in the new IntelliJ UI.
  - On the right, Search Everywhere and Settings.
- Space is kept in the top bar for widgets later phases fill:
  - Phase 6: the git branch.
  - Phase 4: the run configuration, Build, Run and Debug.
- The status bar shows a breadcrumb on the left (project › folder › file), and later the symbol at the caret.
  - A progress area shows background work: indexing, Find in Files, and later clangd and builds.
  - The widgets on the right stay as they are: caret, line ending, encoding, indent, language and read-only.

**Icons**

- The kit has about 50 general icons. The bars need ones for a terminal, git branches, commits, structure,
  problems, run, debug and a database.
- Add them to the kit as a code-tools set in the same outline style, or ship them with CodeMan under
  `src/app/ui/icons/` until the kit takes them.
- File-type icons for the tree and tabs (from Phase 1's list) belong here too: C/C++ sources and headers, CMake,
  Markdown, JSON, git files and folders.

**Done when:**

- The screenshot test shows the panels separated by gaps with rounded corners, in dark and light mode.
- Tool windows open from both bars and move between them.
- The layout survives a restart.
- Scrolling the 1M-line file still takes about 1 ms a frame.

### Phase 3: Language framework, and C/C++ intelligence (6–8 weeks)

Status: **done**, in eight parts ([PHASE3.md](PHASE3.md)).

- **Part 1:** the pack loader, the built-in `cpp` and `cmake` packs, tree-sitter folding and the Structure tool
  window.
- **Part 2:** clangd. CodeMan finds and starts it from the pack, and keeps open files in sync with incremental
  changes. Diagnostics show in the editor and the Problems window. Hover, go to definition with Back and Forward,
  and server status with Restart work too.
- **Part 3:** completion as you type and on Ctrl+Space, with snippets, documentation and resolve, and parameter info.
- **Part 4:** rename, Find Usages, Reformat Code, quick fixes and refactorings on Alt+Enter, Switch Header/Source,
  and applying edits that servers send.
- **Part 5:** semantic highlighting over tree-sitter's colors, and inlay hints.
- **Part 6:** call and type hierarchies, in a Hierarchy tool window.
- **Part 7:** indentation from tree-sitter `indents` queries: Enter, Auto-Indent Lines, and Reformat Code without a
  server.
- **Part 8:** downloading a pinned clangd (23.1.0) when the system has none, checked against its SHA-256.

- The Tier 1 pack loader and format, and the first-party `cpp` and `cmake` packs.
- tree-sitter highlighting, folding, indentation and outline (the Structure tool window).
- A full LSP client: completion (with snippets and resolve), hover, signature help, diagnostics (push and pull),
  go to definition/declaration/type, find usages, rename, document and workspace symbols, code actions and quick
  fixes, formatting (clang-format through clangd), inlay hints, semantic tokens over tree-sitter colors, call
  hierarchy, type hierarchy, and switching between header and source (`textDocument/switchSourceHeader`).
- A Problems tool window, and server status with restart in the status bar.
- clangd setup: find it on the system or download a pinned build; per-project `.clangd` and flags; background
  indexing progress (`$/progress`).

### Phase 4: CMake projects, build and run (3–4 weeks)

Status: **done**, in six parts ([PHASE4.md](PHASE4.md)): the project model, building, running, tests, toolchains,
and Makefile and plain compile_commands.json projects.

- Open a folder with `CMakeLists.txt`: detect presets or create a default build directory, configure, and read the
  CMake File API reply for targets, sources and artifacts. Reconfigure when CMake files change.
- Write `compile_commands.json` and point clangd at it. Show profile switching (Debug or Release, presets) in the
  toolbar.
- Toolchains: detect GCC, Clang and MSVC (through `vswhere` and the developer environment). Ninja or Make.
- Build, rebuild and clean per target. Build output goes into a tool window with problem matchers for GCC, Clang
  and MSVC, so errors are clickable.
- Run configurations: target, arguments, working directory, environment. Output goes to a Run tool window.
- Tests: CTest discovery (`ctest --show-only=json-v1`), run, re-run failed, and a test tree with results.
  GoogleTest, Catch2 and doctest names come through CTest.
- Plain `compile_commands.json` and Makefile projects as a fallback.

### Phase 5: Debugger (4–6 weeks)

Status: **done**, in five parts ([PHASE5.md](PHASE5.md)): a first debug session, more breakpoints, looking at values,
getting places (Run to Cursor, Set Next Statement, threads, attaching), and the adapter per toolchain, with CodeLLDB
to download when there's no debugger. Disassembly, a memory view and core dumps are left for later.

- A DAP client, plus lldb-dap and `gdb -i=dap` adapters, chosen per toolchain (LLDB on macOS; GDB or LLDB on Linux;
  on Windows, lldb-dap for Clang and MinGW builds. MSVC-built code needs a separate decision: see open questions).
- Breakpoints in the gutter: line, conditional, hit count, logpoints, function and exception breakpoints.
- Debug tool window: threads and frames, variables (a lazy tree), watches, the debug console, inline values in the
  editor, and execution point highlighting.
- Run to cursor, set next statement, attach to a process. Later: disassembly, memory view, and core dumps.

**M1, "C++ daily driver"**, is done after Phase 5 plus Phase 6's terminal and git basics. Dogfood: develop
CodeMan and the kit in CodeMan.

### Phase 6: Terminal, VCS and search (3–4 weeks, can overlap Phases 3–5)

Status: **done** ([PHASE6.md](PHASE6.md)). Part 1, the Terminal window, is done: libvterm and a pty, the
user's shell in tabs, colors, scrollback, the clipboard, and links to `file:line`. Part 2, git status, is done:
changed-line markers, file colors in the tree and tabs, and the branch in the status bar. Part 3, committing, is
done: a Commit window (stage, unstage, commit, amend) and a side-by-side diff viewer. Part 4, branches and history,
is done: the Git window's log with each commit's files and diffs, blame in the gutter, a branches popup (switch,
new, remote), and fetch, pull and push. Part 5, getting around, is done: Go to Class and Go to Symbol from an
index of the project's outlines (and clangd's symbols when it runs), and Recent Locations.


- Terminal tool window: libvterm plus a PTY, several tabs, the user's shell, links to `file:line` in output.
- Git: changed-file gutter markers, a Commit tool window (stage, unstage, commit, amend), a side-by-side diff
  viewer, branches (switch, create), log, blame annotations, and push or pull through the git executable.
- Go to file, class or symbol, recent files, and recent locations.

### Phase 7: Java and Kotlin, M2 (5–7 weeks)

Status: **done** ([PHASE7.md](PHASE7.md)). Part 1, Java editing and JDKs, is done: tree-sitter-java and a
`java` pack, the JDKs on the machine, and the project's JDK. Part 2, JDT LS, is done: downloaded at a pinned
version, run on a Java 21+, with its state in CodeMan's data folder, and builds imported only once trusted. Part 3, Gradle and Maven, is done: the build read from its files, a window of its tasks or lifecycle by module, and
runs in the Build window with clickable compiler errors. Part 4 is done: main classes as run configurations, Run and Debug through java-debug in JDT LS (DAP over
TCP), and JUnit results from the build's reports in the Tests window. Part 5, Kotlin, is done: tree-sitter-kotlin and a `kotlin` pack, and kotlin-lsp with pull diagnostics, its
folders in CodeMan's data folder, started only once the project is trusted. Part 6, mixed projects, is done: Kotlin main functions as run
configurations, run and debugged through kotlin-lsp's own JVM debugger (java-debug can't place breakpoints in Kotlin),
breakpoints in Kotlin and Java alike; JDT LS given Kotlin's compiled classes so Java code that uses them resolves; and
servers told of files created, deleted or saved (`workspace/didChangeWatchedFiles`).

- JDK detection and management (find installed JDKs, `JAVA_HOME`, the project's toolchain).
- `java` pack: JDT LS, tree-sitter-java, Maven and Gradle import through JDT LS, java-debug, JUnit test running.
- `kotlin` pack: kotlin-lsp (alpha, see risks), tree-sitter-kotlin, Gradle Kotlin DSL support, debugging through
  java-debug.
- Gradle and Maven tool windows listing tasks and goals, running them with problem matchers.
- Mixed Java and Kotlin projects.

### Phase 8: Extensions v2 and the SDK (4–6 weeks)

Status: **done** ([PHASE8.md](PHASE8.md)). Part 1, the runtime, is done: wasmtime 48 built in from its C API
release, the first WIT world (`sdk/wit/extension.wit`: log, messages, commands), packs with a `"main"` component,
and a sandbox per extension (its own thread and store, 64 MB, 2 s a call; a trap or timeout stops only it), with
its log in an Extensions window. Part 2, the host API, is done: the project's files (kept inside its folder, and out of
`.git` and `.codeman`), open documents, the selection and undoable edits, events, status bar items, quick pick and
input, and commands declared in the manifest with keys and menus (a new Tools menu). Extensions run only their own
commands and a few harmless ones. Part 3, permissions, is done: `files`, `process`, `network` and `commands`, asked for in the
manifest and granted by the user once (kept in their own settings, never a project's, and changed with Extension
Permissions); running programs, HTTP requests, and language servers and debug adapters that extensions start. Part 4, tool windows, is done: declared in the manifest, filled with markup of CodeMan's own
elements (each a kit component; not RML, which would let an extension draw over the app) and JSON data, with events
back to the extension. Part 5, the extension manager, is done: the Extensions window lists the packs with what's wrong
with them, and installs from a folder, a `.cmx` archive or a git URL, asking first; turns them on and off, updates and
removes them, live for code extensions and after a restart for languages. Part 6, the SDK, is done: a guide
(`sdk/GUIDE.md`), Word Count as templates in C++ and Rust, and Zig as a sample language pack with its tree-sitter
grammar built to WebAssembly, which packs can now use (tree-sitter 0.27.2, on the same wasmtime), one file for
every platform and run in a sandbox.

- wasmtime embedded (C API, through prebuilt release artifacts so the build doesn't need a Rust toolchain).
- The WIT host API, the permission model, and per-extension sandboxes with time and memory limits.
- Extension manager UI: install from a folder, a `.cmx` archive or a git URL; enable, disable and update.
- SDK: templates for Rust and C++ extensions, a sample language pack (Rust, Go or Zig as a test that the system
  works for a language we didn't plan for), and documentation.

### Between Phase 8's parts 5 and 6: tools included

Status: **done** ([TOOLS.md](TOOLS.md)). Language servers, debuggers, a JDK (Temurin by default, any other
from the foojay Disco API), Gradle and Maven, without the user installing them: downloaded on first use, or shipped
in the full installer. File > New Project for C++ (CMake), Java (Gradle or Maven) and Kotlin (Gradle).

### Phase 9: Packaging, CI and release (2–3 weeks, partly earlier)

Status: **written** ([PHASE9.md](PHASE9.md)); macOS, Windows and the CI workflows not tried yet. The packages, update checks, crash reports, benchmarks in CI, and docs for users (`docs/user/`) are in.

- Installers: MSI or MSIX on Windows, a signed and notarized `.dmg` on macOS, AppImage and `.tar.gz` on Linux
  (Flatpak later).
- Update checks. Crash reports written locally, with the user choosing whether to send them.
- Startup and typing-latency benchmarks in CI so regressions show up.
- `docs/` for users: getting started, keymaps, writing an extension.

## Risks

| Risk | What we do |
|---|---|
| RmlUi can't draw a big editor fast enough | Measured in Phase 0: it can (1M lines, about 1 ms a frame; PHASE0.md) |
| tree-sitter reparse time grows with the file | Phase 0: parse on a worker from text snapshots; edits shift the old tree meanwhile. First parse of huge files still slow: Phase 2 |
| Completion and hover popups take focus away from the editor | Needed in the kit (it's already on its list); do it before Phase 3 |
| Kotlin LSP is alpha | Pin a version, and keep fwcd's server as a setting. Kotlin is M2, so the server will have had more time |
| Language servers differ in quality | A server per language is a setting, so users can switch. Protocol tests against recorded sessions |
| Debugging MSVC-built code on Windows | Decided in Phase 5: LLDB (lldb-dap or CodeLLDB) with its own PDB reader. No `.natvis`, so standard library types show raw. Not yet tried on Windows |
| wasmtime is a Rust project | Its prebuilt C API release artifacts (Phase 8: they cover components, WASI 0.2 and every target; about 20 MB linked). If that's a problem on a target, use WAMR (pure C) for extensions, and native grammars |
| Bundling clangd, JDT LS and kotlin-lsp makes downloads large | Two installers ([TOOLS.md](TOOLS.md)): a small one that downloads servers, a JDK and build tools on first use without a click (pinned versions, checksums), and a full one with them inside. The system's copy works too |
| Scope: JetBrains has hundreds of people | Protocols over custom engines; C++ first; M1 is the bar before anything else |
| Rounded clipping doesn't apply to the editor's own drawing | Check it first in Phase 2.5. Otherwise keep the editor inset from the panel's corners |
| Kit changes break CodeMan | Pin the kit at a tag; work on both side by side through `../Tm-UI-Kit-Cpp` |

## Open questions

1. **Kit or CodeMan?** Do split panes, the tree view and tooltips go into the kit (recommended, since they are
   generic), and should docking go there later?
2. **Windows C++ debugging:** decided in Phase 5. MSVC-built code is debugged with LLDB (lldb-dap from the LLVM
   installer, or the CodeLLDB CodeMan downloads), which reads PDBs with its own reader. gdb is never chosen for it.
   Microsoft's own adapter (`vsdbg`) is licensed for Microsoft products only, so it can't be used. What LLDB lacks is
   `.natvis`: standard library types show their insides. Revisit if that's too rough in use.
3. **License** for CodeMan: decided in Phase 9, MIT like the kit (`LICENSE`, `THIRD_PARTY_NOTICES.md`).
4. **Extension languages:** is Rust plus C/C++ enough for Tier 2 authors at first, or does Kotlin/Wasm matter early,
   given the Kotlin audience?
5. **Grammar delivery:** WASM-only for third-party grammars (simplest for authors), or allow native libraries too?
6. **Keymap:** start with IntelliJ's default shortcuts, or VS Code's? Phase 1 went with IntelliJ's (Ctrl+Shift+N, Ctrl+Shift+A,
   double Shift, Alt+1), with Ctrl+P and Ctrl+Shift+P also bound so VS Code habits work; a full VS Code keymap can be
   a settings preset.
