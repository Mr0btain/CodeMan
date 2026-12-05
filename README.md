# CodeMan

An IDE in the spirit of IntelliJ IDEA and CLion, written in C++ on
[Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp). C and C++ first, then Java and Kotlin; other languages
come in as extensions.

Phase 0 (the spike) is in: a code editor element on the kit, tree-sitter highlighting and a language server
client. See [docs/PLAN.md](docs/PLAN.md) for the plan and [docs/PHASE0.md](docs/PHASE0.md) for the spike.

```bash
cmake --preset release          # Windows: windows-x64 or windows-arm64; macOS: macos-universal
cmake --build --preset release
./build/release/spike/codeman-spike            # a generated 1,000,000 line C++ file
./build/release/spike/codeman-spike --lsp      # diagnostics from clangd
ctest --test-dir build/release
```

Builds for Windows (x64, arm64), Linux (x64, arm64) and macOS (universal). The UI kit comes from a checkout at
`../Tm-UI-Kit-Cpp` if there is one, otherwise from GitHub at the release pinned in `CMakeLists.txt`.
