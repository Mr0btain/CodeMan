# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

CodeMan is an IDE in the spirit of IntelliJ IDEA and CLion, written in C++20 on
[Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp) (RmlUi + SDL3). It does C and C++ first, then Java and
Kotlin, and other languages come in as extensions. `docs/DEVELOPING.md` holds the architecture, the decisions,
the security rules, the traps found so far and what's not done; read it before larger changes. `docs/user/` is the
user guide, and `tests/docs_tests.cpp` checks it against the code.

## Build and test

**Limit build parallelism to `-j4`.** The dev machine is an 8-core arm64 laptop with 14 GB of RAM. A full rebuild
at ninja's default parallelism (for example, after changing anything in `cmake/Dependencies.cmake`) has frozen it.

```bash
# Local: the dev preset (CMakeUserPresets.json) reuses the kit's downloaded dependencies
cmake --preset dev
cmake --build build/dev -j4

./build/dev/tests/codeman-tests                          # unit tests (doctest)
./build/dev/tests/codeman-tests -tc="new C++ projects"   # one test case; -ts=<suite>, wildcards allowed
ctest --test-dir build/dev                               # unit tests + the kit's rules check

./build/dev/src/app/codeman [folder]                      # the IDE
./build/dev/src/app/codeman --selftest <snapshot dir>     # drives the real app with SDL events; exits 0 if all pass
./build/dev/src/app/codeman --bench                       # startup, typing and scrolling timings (1,000,000-line file)
./build/dev/src/app/codeman --bench --bench-json out.json && tests/bench-report.py out.json --baseline old.json

cd build/dev && cpack                                     # this platform's packages (cmake/Packaging.cmake)
cmake --install build/dev --component codeman --prefix <folder>   # what a package holds
packaging/linux/make-appimage.sh <installed folder> <out.AppImage>
```

- The self-test is a long run (up to ~20 minutes). Run it in the background with a timeout and write its output
  to a file. It's written in `src/app/main.cpp`, and new UI features get checks there.
- Public presets are `debug`, `release`, `macos-universal`, `windows-x64` and `windows-arm64`. CI
  (`.github/workflows/ci.yml`) builds all five targets, runs the tests everywhere, and runs the self-test under
  Xvfb on Linux.
- The kit comes from `../Tm-UI-Kit-Cpp` if that checkout exists, otherwise from the tag in `CMakeLists.txt`.
- Packaging (`docs/DEVELOPING.md`): install rules are in the `codeman` component, since the dependencies have
  their own. `-DCODEMAN_BUNDLE_TOOLS=ON` makes the full package (the tools inside, from `cmake/BundleTools.cmake`;
  a large download). `.github/workflows/release.yml` builds every package from a `v*` tag, which must match the
  version in `CMakeLists.txt`.
- `-DCODEMAN_WASM=OFF` builds without wasmtime. Code extensions still load as packs, but they report that they
  can't run.
- `tmui_check_rules` (in ctest) enforces that `src/ui`, `src/app` and `spike/ui` style only through the kit: no
  hard-coded colors, sizes, radii or fonts.
- Test extensions (`tests/extensions/*.wasm`, including the SDK templates' builds) are checked in. Rebuild them
  with `tests/extensions/build.sh`, which needs `WASI_SDK` and `wit-bindgen` (and cargo's `wasm32-wasip2` target
  for the Rust template). `sdk/samples/zig/build-grammar.sh` rebuilds the Zig sample's Wasm grammar.

## Architecture

Three static libraries and the app (`src/CMakeLists.txt`):

- **`codeman-core`** has no UI: the piece-tree `TextBuffer`, the edit model, commands, settings, processes, file
  watching, tree-sitter syntax (parsing runs on a worker thread), the LSP and DAP clients, project models (CMake
  File API and presets, CTest, Make, Gradle and Maven, JDKs, run configurations), git, the terminal (libvterm and
  a PTY), and pack loading and installation (`ext/Packs`, `ext/Installer`).
- **`codeman-ext`** is the WebAssembly host for code extensions (`ext/WasmHost.cpp`, wasmtime's C API, prebuilt
  and pinned with SHA-256 in `cmake/Wasmtime.cmake`). Each extension gets its own store, thread, 64 MB memory
  limit, 2 s time limit per call, and an empty WASI. `WasmHostNone.cpp` stands in when `CODEMAN_WASM=OFF`.
- **`codeman-ui`** holds kit-based elements: the editor element, text layout, keymap, markdown and the terminal
  element.
- **`src/app`** is the `codeman` executable. `Workbench` is the main window and owns every feature controller
  (`Builds`, `Runs`, `Debugs`, `Vcs`, `CodeInsight`, `LanguageServers`, …) and every tool window (`*View`).
  Everything the user can do is a command in `Workbench::commands()`, which the menus, the keymap and Find Action
  all reach.

**Language support comes in packs.** A pack is a folder with a `codeman-extension.json` manifest (see
`extensions/README.md`).
- **Tier 1** packs hold only data: languages, tree-sitter grammars and query files (highlights, folds, outline,
  indents), and language servers.
- **Tier 2** packs add a WebAssembly component (`"main": "extension.wasm"`) built against the WIT API in
  `sdk/wit/extension.wit` (`codeman:extension`).

The first-party packs in `extensions/` (cpp, cmake, java, kotlin) are embedded in the binary through
`cm_embed_tree`. Their grammars are linked statically (`cm_grammar_*`, from `cmake/Dependencies.cmake`). Packs in
`<data folder>/extensions/` load at start and can add or replace languages. A language's grammar can also be
a native library or tree-sitter Wasm (`syntax/WasmGrammars`, run in wasmtime with a pooled store per parser).
Language servers, JDKs, Gradle and Maven are downloaded at pinned versions when the system has none
(`docs/DEVELOPING.md`). `sdk/` holds what extension authors use: `GUIDE.md`, the WIT API, templates and samples.

## Conventions

- Commit subjects name the area and the change, like `New Project: Maven reads no .mvn from the folders around the
  project`. Update `docs/DEVELOPING.md` when a decision, a trap or a known gap changes, and `docs/user/` when
  something users see changes (shortcuts and settings are checked by the unit tests).
- Comments and docs are written in plain, direct sentences that say what the code does and why.
- Treat project content as untrusted: CMake configure, build tools and extensions run only in trusted projects.
  Extensions are sandboxed and get only the permissions they declare.
