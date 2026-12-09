# CodeMan

An IDE in the spirit of IntelliJ IDEA and CLion, written in C++ on
[Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp). C and C++ first, then Java and Kotlin; other languages
come in as extensions.

Phases 1, 2 and 2.5 are in.

- **Phase 1 (the shell):** the `codeman` app opens a folder as a project. It has a project tree, editor tabs in up
  to two groups, IntelliJ-style shortcuts, Go to File, Find Action and Search Everywhere, file watching, JSON
  settings, recent projects and session restore.
- **Phase 2 (the editor core):** a piece-tree buffer, multiple carets, grouped undo, IntelliJ's editing commands,
  soft wrap, encodings and line endings, find and replace, Find in Files, autosave and a large-file mode.
- **Phase 2.5 (the workbench look):** rounded panels on the window background, tool-window bars down both edges
  (drag a button to move its window), a project widget, a ☰ main menu, a status-bar breadcrumb, and file-type icons.
- **Phase 3 (language support):** language packs (C++ and CMake built in, more from the data folder),
  code folding, a Structure tool window, and clangd: diagnostics and a Problems window, hover, go to definition, completion, parameter info, rename, find usages, reformat, quick fixes, semantic highlighting, inlay hints, call and type hierarchies, indentation from the syntax tree, and downloading a pinned clangd when the system has none.
- **Phase 4 (CMake projects, in progress):** profiles from CMake presets, configuring in a trusted project, targets
  from CMake's File API, a CMake tool window, clangd pointed at the build's `compile_commands.json`, and Build,
  Rebuild and Clean per target with clickable compiler errors in a Build window, run configurations with a Run
  window, and CTest's tests in a Tests window.

See [docs/PLAN.md](docs/PLAN.md) for the plan, [docs/PHASE0.md](docs/PHASE0.md) for the spike,
[docs/PHASE1.md](docs/PHASE1.md) for the shell, [docs/PHASE2.md](docs/PHASE2.md) for the editor,
[docs/PHASE2.5.md](docs/PHASE2.5.md) for the workbench look, [docs/PHASE3.md](docs/PHASE3.md) for language
support and [docs/PHASE4.md](docs/PHASE4.md) for CMake projects.

```bash
cmake --preset release          # Windows: windows-x64 or windows-arm64; macOS: macos-universal
cmake --build --preset release
./build/release/src/app/codeman [folder]       # the IDE
./build/release/src/app/codeman --bench        # scroll timings for a 1,000,000 line file in the full workbench
./build/release/spike/codeman-spike            # the Phase 0 spike: a generated 1,000,000 line C++ file
./build/release/spike/codeman-spike --lsp      # diagnostics from clangd
ctest --test-dir build/release
```

Builds for Windows (x64, arm64), Linux (x64, arm64) and macOS (universal). The UI kit comes from a checkout at
`../Tm-UI-Kit-Cpp` if there is one, otherwise from GitHub at the release pinned in `CMakeLists.txt`.

## Packages

`cpack` in a build folder makes this platform's packages: a `.tar.gz` on Linux (and an AppImage with
`packaging/linux/make-appimage.sh`), a `.dmg` on macOS, an MSI and a `.zip` on Windows. `-DCODEMAN_BUNDLE_TOOLS=ON`
makes the full ones, with the language servers, debuggers, Gradle, Maven and a JDK inside. A `v*` tag builds them
all in CI and makes a release. See [docs/PHASE9.md](docs/PHASE9.md).

## License

CodeMan is MIT licensed (see [LICENSE](LICENSE)). What it builds in is listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
