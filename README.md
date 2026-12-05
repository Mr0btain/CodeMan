# CodeMan

An IDE in the spirit of IntelliJ IDEA and CLion, written in C++ on
[Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp). C and C++ first, then Java and Kotlin; other languages
come in as extensions.

Phases 1 and 2 are in.

- **Phase 1 (the shell):** the `codeman` app opens a folder as a project. It has a project tree, editor tabs in up
  to two groups, IntelliJ-style shortcuts, Go to File, Find Action and Search Everywhere, file watching, JSON
  settings, recent projects and session restore.
- **Phase 2 (the editor core):** a piece-tree buffer, multiple carets, grouped undo, IntelliJ's editing commands,
  soft wrap, encodings and line endings, find and replace, Find in Files, autosave and a large-file mode.

See [docs/PLAN.md](docs/PLAN.md) for the plan, [docs/PHASE0.md](docs/PHASE0.md) for the spike,
[docs/PHASE1.md](docs/PHASE1.md) for the shell and [docs/PHASE2.md](docs/PHASE2.md) for the editor.

```bash
cmake --preset release          # Windows: windows-x64 or windows-arm64; macOS: macos-universal
cmake --build --preset release
./build/release/src/app/codeman [folder]       # the IDE
./build/release/spike/codeman-spike            # the Phase 0 spike: a generated 1,000,000 line C++ file
./build/release/spike/codeman-spike --lsp      # diagnostics from clangd
ctest --test-dir build/release
```

Builds for Windows (x64, arm64), Linux (x64, arm64) and macOS (universal). The UI kit comes from a checkout at
`../Tm-UI-Kit-Cpp` if there is one, otherwise from GitHub at the release pinned in `CMakeLists.txt`.
