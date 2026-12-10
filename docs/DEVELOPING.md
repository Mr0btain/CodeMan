# Developing CodeMan

How CodeMan is built, the decisions behind it, the traps found on the way, and what's known to be missing. Building
and testing commands are in [CLAUDE.md](../CLAUDE.md) and the [README](../README.md); what users see is in
[docs/user](user/README.md).

## Goals

- A C++ developer opens a CMake project, edits it with full code intelligence, and builds, runs, tests and debugs it
  without leaving CodeMan. Java and Kotlin (Gradle and Maven) work to the same level.
- Fast: about 1 s to start, a keystroke on screen within a frame (≤ 16 ms), smooth scrolling in 1,000,000-line files.
  CI measures these (see [Benchmarks](#benchmarks)).
- Windows x64 and arm64, Linux x64 and arm64, macOS universal: the kit's targets.
- Looks like a Tm app. Nothing in CodeMan picks its own colors, sizes or fonts: `tmui_check_rules` (in ctest) fails
  on any in `src/ui`, `src/app` and `spike/ui`.

Out of scope: remote development, collaborative editing, an AI assistant, screen readers (the kit has none), and a
hosted extension marketplace.

## The big decision: protocols, not our own index

JetBrains IDEs have their own parsers and indexes per language. CodeMan uses the shared protocols instead, as VS
Code, Zed and Helix do, and spends its own work on the editor, the project model, running and debugging, and the UI.

| Layer | Standard | Gives |
|---|---|---|
| Syntax | tree-sitter grammars and `.scm` queries | Highlighting, folding, indentation, the outline; works before a server is up |
| Semantics | LSP 3.17 | Completion, diagnostics, navigation, rename, hover, code actions, inlay hints, semantic tokens, hierarchies, formatting |
| Debugging | DAP | Breakpoints, stepping, variables, watches, threads, the console |
| Builds | CMake File API and presets, make's database, Gradle and Maven | Targets, run configurations, `compile_commands.json` for clangd |

## Decisions

| Topic | Decision | Why |
|---|---|---|
| UI | Tm-UI-Kit-Cpp (RmlUi 6.3, SDL3; DX12 on Windows, OpenGL 3.3 elsewhere) | Ours; theming, overlays, focus and IME work |
| Editor | A custom RmlUi element (`src/ui/EditorElement`) drawing its own glyphs with RmlUi's font engine, per-line geometry cached | RmlUi's text elements are for forms; this draws 1M lines in about 1 ms a frame |
| Text buffer | Piece tree with a line index, UTF-8, blocks that never move | Cheap edits and undo; snapshots other threads can read |
| Syntax | tree-sitter, always parsed on a worker | A reparse costs ~60 ms at 1M lines. An edit shifts the old tree at once; the new one replaces it when ready |
| LSP and DAP clients | Our own, on nlohmann/json, over stdio (DAP also TCP) | Small and under our control; UTF-8 positions where servers allow |
| Servers | clangd; Eclipse JDT LS; JetBrains' kotlin-lsp | The best available for each |
| Debuggers | gdb's DAP mode (gdb 14+), lldb-dap, CodeLLDB (downloadable, 45–56 MB); java-debug; kotlin-lsp's own debugger for Kotlin | All speak DAP; java-debug can't place breakpoints in `.kt` files |
| Windows C++ debugging | LLDB (lldb-dap or CodeLLDB) with its own PDB reader | Microsoft's `vsdbg` is licensed for Microsoft products only. No `.natvis`, so standard types show raw. Not yet tried on Windows |
| Terminal | libvterm and a PTY (`forkpty`, ConPTY) | Proven emulation |
| Git | The `git` executable, porcelain output | Behaves exactly like the user's git; no libgit2 |
| File watching | efsw | One interface over inotify, FSEvents, ReadDirectoryChangesW |
| Search | Our own, multi-threaded, PCRE2, honours `.gitignore` | No ripgrep to ship |
| Downloads | The system's curl, SHA-256, miniz | No TLS library in the app |
| Extensions | Data-only packs, and WebAssembly components in wasmtime (prebuilt C API, pinned) | Most language support needs no code; code runs sandboxed. Native plugins break across compilers and crash the IDE |
| Settings | JSON with comments; defaults, then the user's, then the project's `.codeman/settings.json` | Easy to diff and share |
| Keymap | IntelliJ's, with Ctrl+P and Ctrl+Shift+P also bound; rebound in Settings > Keymap or `keybindings` | The audience; VS Code habits mostly work |
| Marking a symbol's uses | The server's `textDocument/documentHighlight`, else the word at the caret on screen (not in keywords, comments or strings) | Exact where a server knows; still useful without one |
| Tool-window buttons | Only those that apply to the project: CMake, Gradle or Maven, build, run, debug, tests, Git | Fewer buttons that do nothing; a window that's busy keeps its button |
| License | MIT, like the kit (`LICENSE`, `THIRD_PARTY_NOTICES.md`) | |

## Architecture

```
┌───────────────────────── CodeMan process ──────────────────────────┐
│ UI (the kit): workbench, editor element, tool windows              │
│ Services: commands, keymap, settings, project model, buffers,      │
│   syntax, LSP/DAP clients, processes, search, git, extension host  │
└────────┬──────────────┬───────────────┬───────────────┬────────────┘
         │ stdio        │ stdio / TCP   │ pipes         │ PTY
   clangd, jdtls,   gdb, lldb-dap,  cmake, ninja,    shells in the
   kotlin-lsp, …    java-debug, …   gradle, git, …   terminal
```

- **Libraries** (`src/CMakeLists.txt`): `codeman-core` has no UI and is what the unit tests cover; `codeman-ext` is
  the wasmtime host (`WasmHostNone.cpp` with `-DCODEMAN_WASM=OFF`); `codeman-ui` holds the kit-based elements; and
  `src/app` is the executable, where `Workbench` owns every feature controller and tool window.
- **Threads.** UI on the main thread. Parsing, search, protocol I/O and process pipes run on workers and hand results
  back with `tmui::App::post`. Handlers that may outlive their owner (at shutdown, or a server's late reply) check a
  liveness token before touching it.
- **Everything is a command** (`Workbench::commands()`): menus, the keymap, Find Action and extensions all run
  commands by id, which is what makes keymaps and extensions work.
- **Language support comes in packs** (`extensions/`, embedded with `cm_embed_tree`; more in `<data>/extensions/`).
  The manifest format is in [extensions/README.md](../extensions/README.md), and writing one in
  [sdk/GUIDE.md](../sdk/GUIDE.md). First-party packs use no private API.

## Security rules

A cloned folder is untrusted, and so is a pack until the user installs it. These rules came out of reviews, and each
has self-test checks:

- **Nothing in a project runs until it's trusted.** CMake configure, make's dry run (it runs `$(shell …)` and
  `$(MAKE)` lines), Gradle and Maven imports, and servers that run the build all wait for Trust Project.
- **A project's settings can't choose what runs or what's allowed.** Settings that name a program or its arguments,
  downloads, shortcuts, extension permissions and enablement are read with `Settings::getFromUser` / `userValue`.
  `docs/user/settings.md` marks them "yours only"; keep it and the code in step when adding one.
- **Edits from servers** to files that aren't open are written only inside the project, after resolving links.
- **Git runs the repository's own hooks and helpers only after asking.** Status runs with `--no-optional-locks`;
  stage and unstage turn hooks off (`git add` runs `post-index-change`). Config is read by git itself, not parsed.
- **Extensions**: their own store, thread, 64 MB, 2 s per call, empty WASI. They can't write build files, `.git` or
  `.codeman` (including nested repositories, odd casing on Windows, and dangling links) or run arbitrary commands
  without permission. Panel markup is CodeMan's own elements, so an extension can't imitate the app. Installing
  limits zip sizes, never loads a staged pack, refuses URLs with credentials, and forgets permissions when a pack
  with the same id comes from somewhere else.

## Packaging, releases and crash reports

- **Version** in `project(CodeMan VERSION …)`, generated into `codeman/Version.hpp`. A release tag is `v<version>`,
  or the release workflow stops.
- **Packages** (`cmake/Packaging.cmake`, `cpack`): `.tar.gz` and an AppImage (`packaging/linux/make-appimage.sh`,
  appimagetool and runtime pinned by SHA-256) on Linux; a `.dmg` on macOS; an MSI (WiX 5) and a `.zip` on Windows.
  Install rules are all in the `codeman` component, because the dependencies have their own. Linux packages link
  libstdc++ statically and are built on Ubuntu 22.04, so need glibc 2.35+. `-DCODEMAN_BUNDLE_TOOLS=ON` makes the
  full package, with the tools in `lib/codeman/tools` (Linux), `Contents/Resources/tools` (macOS) or `tools\`.
- **Signing** (`packaging/sign.cmake`) happens only when the environment has the keys; macOS needs the JIT
  entitlement for wasmtime and the JDK.
- **Tools** a project needs are found on the system, then in the bundled folder, then downloaded at the version a
  pack pins (`tools.download`). JDKs come from the foojay Disco API (Temurin by default). `cmake/BundleTools.cmake`
  fills the full package's folder.
- **Update checks** read GitHub's latest-release API (`CODEMAN_UPDATE_URL`) once a day; nothing is downloaded. It
  answers 404 until the first release exists.
- **Crash reports** (`src/core/CrashReports.cpp`) are written by signal handlers on their own stack (POSIX) or an
  unhandled-exception filter (Windows), to `<data>/crashes/`. At the next start the user can open a GitHub issue
  filled in with it. Packages are stripped, so CI keeps the unstripped binary (and the PDB on Windows) as a
  `symbols-*` artifact for 90 days; read a stack with `addr2line -f -C -e codeman 0x…` (Linux) or `atos` (macOS).
  wasmtime handles its own traps with signals, so the handlers chain to whatever was installed before.

## CI

`.github/workflows/ci.yml` builds the five targets and runs the unit tests and rules check everywhere; Linux runs the
self-test and benchmark under Xvfb with Mesa's software renderer. `release.yml` builds every package from a `v*` tag
and makes a release. `.gitea/workflows/` holds the same for Gitea Actions, where each target can be turned off; see
[Gitea](#gitea).

### Benchmarks

`codeman --bench --bench-json out.json` measures startup, opening a project and a file, typing latency (each
keystroke from its SDL event to the frame that shows it, and to its highlighting), and typing and scrolling in a
1,000,000-line file. `tests/bench-report.py` compares a run with the last one on `main` (a warning past 50% and
3 ms slower) and with `tests/bench-budgets.json` (over a budget fails). The budgets are first guesses, 10–25 times a
release build on the arm64 dev laptop, until CI's own numbers are in. The same build varies by 2x between runs on
the laptop, so only budgets fail CI.

### Gitea

Gitea Actions reads `.gitea/workflows/` (and then ignores `.github/workflows/`). Those files are made from GitHub's
by `.gitea/make-workflows.py`: edit GitHub's, then run it. GitHub's CI fails if they've fallen behind
(`--check`). What differs:

- **Each build target is a job of its own** that runs unless its repository variable is `false`, so a target with no
  runner can be turned off rather than wait in the queue forever. Set them in the repository's (or organisation's)
  **Settings > Actions > Variables**:

  | Variable | Default | |
  |---|---|---|
  | `CI_LINUX_X64`, `CI_LINUX_ARM64`, `CI_MACOS`, `CI_WINDOWS_X64`, `CI_WINDOWS_ARM64` | on | `false` turns that target off, in CI and in releases |
  | `CI_LINUX_X64_RUNNER`, … (one per target) | GitHub's labels (`ubuntu-24.04`, `macos-latest`, `windows-latest`, …) | The `runs-on` label of your runner, for CI |
  | `CI_RELEASE_LINUX_X64_RUNNER`, … (one per target) | GitHub's labels | The runner label for building a release's packages |
  | `CI_RELEASE_RUNNER` | `ubuntu-24.04` | Where the release itself is made |

- **Releases and CI don't share runners by design.** CI builds pull requests, and their code runs on the runner; on
  a self-hosted runner that keeps its files (a host runner), it could leave something behind for the next job. The
  release's jobs hold the signing keys and the token that publishes, so their runner variables never fall back to
  CI's. Give release runners labels of their own and set the `CI_RELEASE_*` variables; run CI for pull requests on
  runners that start clean each job (Docker or another container), or don't let Gitea run CI for pull requests from
  forks. With every variable at its default the labels are the same, which is only safe if every runner starts clean.

- **Artifacts** use christopherHX's `gitea-upload-artifact` and `gitea-download-artifact`, as GitHub's v4 actions
  refuse to run on Gitea. They're a third party's and their `v4` is a branch, so the generator pins them to a
  commit (`UPLOAD_ARTIFACT`, `DOWNLOAD_ARTIFACT`); move the pins on purpose, after reading the change. GitHub's own
  actions keep the refs GitHub's workflows give them. Every action is named by its full GitHub URL.
- **Secrets stay in the steps that use them.** The Windows signing password is in the package and signing steps'
  `env`, not `GITHUB_ENV`, where every later step (artifact actions included) could read it.
- **`hashFiles()` isn't supported** in Gitea's expressions, so steps check for files themselves and the tool cache's
  key is hashed in a step. The benchmark table goes to the job summary only where there is one.
- **The release** is made with Gitea's API: the `RELEASE_TOKEN` secret (a token with repository write access), else
  the job's own token. A target turned off is left out of the release; one that failed stops it. Gitea's attachment
  size limit (`[attachment] MAX_SIZE`) must allow the full packages, which are hundreds of MB.
- **Runners**: variables in `runs-on` need Gitea 1.22 or newer. Linux jobs use `sudo apt-get`, so a Docker runner needs
  an image with sudo (catthehacker's `ubuntu:act-*` images have it). macOS and Windows need host runners, and Windows
  needs Git's `bash` on the `PATH`. Not tried on a Gitea instance yet.

## Testing

- **Unit tests** (doctest, `tests/`): core logic, protocol clients against a stand-in server, real crashes in a
  forked child, and the user docs against the code (`docs_tests.cpp`: the keymap table, the settings list, links).
- **The self-test** (`codeman --selftest <dir>`, in `src/app/main.cpp`) drives the real app with SDL events and real
  servers, debuggers and git, and writes screenshots. It takes up to 20 minutes. New UI features get checks there.
- **Known flaky checks**: clangd's call hierarchy (timing), "Resume runs to the end" (gdb's output can come after
  its exit event), and "Clicking a bar button opens its window" have each failed once and passed on a rerun.

## Traps found on the way

**RmlUi and the kit**

- RmlUi's SDL code sends Enter twice: a key-down and a `"\n"` text input. The editor and the terminal act on one.
- Restarting SDL text input cancels an IME composition, so the editor never re-activates it while composing.
- RmlUi's SDL backend maps no key to `=`; an SDL event filter turns `SDLK_EQUALS` into `SDLK_PLUS`.
- Text placed straight in a flex container isn't drawn; wrap it in a span.
- `#id` beats `.cm-hidden`, so hiding needs a rule per element.
- A closed dialog's document lingers, hidden. A dialog's actions don't close it: each must call `close()`.
  A description past two lines is clipped.
- A drag ends with a click; bar buttons ignore a click after a drag of more than 4 dp.
- Replacing a row's contents between the two clicks of a double click breaks RmlUi's `dblclick`, so lists detect
  double clicks themselves by time and distance (`listenDoubleClick` in `src/ui/Listen.hpp`). Read what was pressed
  before selecting a row: selecting draws the rows again, and the pressed element is gone.
- An open menu is a modal overlay, so the menu bar under it sees no pointer. Switching menus on hover and closing a
  submenu read the pointer from the overlay's own document (`Workbench::followMenuBar`, `addSubmenu`). A submenu
  closes only when the pointer is on another of the parent's items and not on a slant towards the submenu: closing
  on anything outside the item closed it on the way across the menu's padding.
- A kit menu item's hover tint never shows: the item's height comes from `min-height`, and RmlUi gives the
  absolutely placed `.tm-tint` (`top: 0; bottom: 0`) no height there. `workbench.rcss` colors the item itself
  instead. Its rules start with `.tm-menu`: a menu's document merges the kit's sheets and then the app's, and a tie
  in specificity goes to the kit's. The self-test checks the drawn color and size, not just `:hover` (a check of the
  tint's opacity once passed with nothing on screen). The fix belongs in the kit.
- A press outside a menu and its submenu closes both: the kit closes the submenu and stops the press there, and
  `addSubmenu` closes the parent from a listener on the submenu's document.
- RmlUi starts a drag from the hovered element, after the mousedown handlers. Drawing an element's children again in
  its mousedown handler clears the hover, and no drag starts: editor tabs draw again only when their RML changes.
  A dragged element must stay in the DOM, so a dragged tab's neighbours move across it (`EditorArea::moveTab`).
- The kit sets the pixel ratio from the display every frame, so `workbench.scale` goes in through the window's
  `scale` option at start, and changing it needs a restart. A kit option for a scale factor would make it live.
- RmlUi draws only fonts loaded into it: `editor.font.family` is looked up among the system's font files by name
  (`src/ui/FontFiles.cpp`) and loaded once.
- An editor in a hidden tab has no size; it doesn't scroll until laid out.
- Listeners can run after their owner is gone at shutdown (`Rml::Shutdown` sends `mouseout`).

**tree-sitter**

- In highlight queries the last matching pattern wins, so general patterns go first.
- Compiling queries is slow (C++'s outline: 40 ms); compiled queries are shared, read-only. Folds and the outline over
  a big file take a third of a second, so they run on the parse worker.
- A Wasm store costs more than a parse (2–5 ms), so stores are pooled. tree-sitter 0.27.2 matches wasmtime 48.

**Servers and debuggers**

- clangd: no answer inside a broken expression; same-named functions share a symbol id; workspace/symbol returns the
  whole include graph (CodeMan keeps the project's); no Linux arm64 build to download.
- A server's JSON can have the wrong types; messages are handled inside a try.
- Stop servers before the objects their late replies reach.
- JDT LS needs the source folders given, and writes into its `-configuration` folder (each workspace gets its own).
  It splits Gradle arguments at spaces, so the Kotlin init script's path can't have one.
- kotlin-lsp needs a Gradle project, nothing for Java files, `"tool": "java"` in launches, and differs from
  java-debug (URIs for sources, changing thread ids, `terminated` before `exited`). `CODEMAN_DAP_LOG=<file>` logs every
  DAP message.
- gdb's DAP mode: answers `launch` only after `configurationDone`; frame ids start at 0; the hit count is an ignore
  count; the console runs gdb commands; no `goto` (CodeMan uses `tbreak` and `jump`); its own messages come as the
  program's stdout.
- Attaching on Linux may be refused by Yama's `ptrace_scope`.
- A JDK on the `PATH` may be only a runtime: look for `bin/javac`.

**Processes and platforms**

- Builds run as a process group (or job), or killing `cmake --build` leaves Ninja running.
- `Process::wait` uses `waitid(WNOWAIT)`, so `terminate()` from another thread can't kill a reused pid.
- `POSIX_SPAWN_SETSID` already makes a process group; asking for both fails.
- Windows-1252's five unmapped bytes round-trip as C1 controls. Glob matching is memoized (hostile `.gitignore`).
- A full rebuild at ninja's default parallelism froze the 14 GB dev laptop: build with `-j4`.

## Not done yet

- **Never tried:** the macOS and Windows packages, crash handlers (Windows' isn't even compiled yet), ConPTY,
  signing and notarization, and the release and benchmark workflows themselves.
- **Editor**: a sticky scope header; folding state kept in the session; re-indenting as `}` is typed; smarter
  indentation inside ERROR nodes; ligatures (the kit has no HarfBuzz).
- **Language features**: postfix and smart completion; go to type and implementation; a choice when go to
  definition has several results; semantic token deltas; renames that rename files; document symbols in Search
  Everywhere.
- **The kit** should take: popups that keep focus in the editor, tooltips, a tree view, split panes, menus with
  separators and submenus (CodeMan opens a second menu beside the item), a context menu at the mouse, a code text style and syntax color tokens, a close-request
  hook, `App::after(ms)` timers, a window focus event, and the dialog height fix. CodeMan has its own stand-ins.
