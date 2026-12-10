# CodeMan

An IDE in the spirit of IntelliJ IDEA and CLion, written in C++ on
[Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp). C and C++ first, then Java and Kotlin; other languages
come in as extensions.

- **Languages**: C and C++ (clangd), Java (Eclipse JDT LS) and Kotlin (kotlin-lsp), with errors as you type,
  completion, navigation, rename, quick fixes and reformatting. Others come as extensions.
- **Projects**: CMake (with presets), Makefiles, Gradle and Maven; New Project makes one that builds and runs.
- **Build, run, test and debug**: build targets, run configurations, CTest and JUnit, and a debugger (gdb,
  lldb-dap, CodeLLDB and java-debug).
- **Git**, a terminal, and IntelliJ's keyboard shortcuts.
- **Tools on demand**: a language server, debugger, JDK, Gradle or Maven downloads the first time a project needs
  one; the full package has them inside.

## Using it

Download it from the [releases](https://github.com/Mr0btain/CodeMan/releases) for Windows, macOS or Linux, then read
the [user guide](docs/user/README.md): [getting started](docs/user/getting-started.md),
[keyboard shortcuts](docs/user/keymap.md), [settings](docs/user/settings.md) and
[extensions](docs/user/extensions.md). To write an extension, see the [SDK guide](sdk/GUIDE.md).

## Building it

Work goes in phases: [docs/PLAN.md](docs/PLAN.md) holds the plan, and `docs/PHASEn.md` records what each phase
built and found. Phases 1 to 9 are in; Phase 9 ([docs/PHASE9.md](docs/PHASE9.md)) is packaging and release.

```bash
cmake --preset release          # Windows: windows-x64 or windows-arm64; macOS: macos-universal
cmake --build --preset release
./build/release/src/app/codeman [folder]       # the IDE
./build/release/src/app/codeman --bench        # startup, typing and scrolling timings in the full workbench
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
