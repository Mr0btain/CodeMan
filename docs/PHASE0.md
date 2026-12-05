# Phase 0: Spike

Status: **in progress**. Everything below runs on Linux arm64. CI for all five targets is written
(`.github/workflows/ci.yml`) but hasn't run yet: CodeMan has no remote. clangd isn't installed on the development
machine yet, so the LSP client is proven against a stand-in server, not against clangd itself.

## What's here

| Path | What it is |
|---|---|
| `CMakeLists.txt`, `CMakePresets.json`, `cmake/` | The build. Tm-UI-Kit-Cpp through the kit's own `cmake/TmUiKit.cmake` at `v0.1.0` (or a checkout next to this repo), tree-sitter 0.25.9 with the C++ grammar, nlohmann/json, doctest. Same five presets as the kit |
| `src/core/TextBuffer` | Piece table with a line index, stable storage blocks and thread-safe snapshots |
| `src/core/Process` | Child process with piped stdio: `posix_spawn` on Linux and macOS, `CreateProcess` on Windows |
| `src/syntax/Syntax` | tree-sitter parsing (background reparse) and highlight queries, with `#eq?`, `#match?`, `#any-of?` |
| `src/lsp/LspClient` | LSP over stdio: initialize (UTF-8 positions when offered), didOpen and didChange, diagnostics |
| `src/ui/EditorElement` | `<cm-editor>`, the code editor as a custom RmlUi element |
| `spike/` | `codeman-spike`: the editor in a kit window, with `--bench`, `--selftest`, `--lsp` and `--screenshot` |
| `tests/` | Unit tests, a stand-in language server (`codeman-fake-lsp-server`) and the kit's rules check |

## Running it

```bash
cmake --preset release            # Windows: windows-x64 or windows-arm64; macOS: macos-universal
cmake --build --preset release
./build/release/spike/codeman-spike                  # a generated 1,000,000 line C++ file
./build/release/spike/codeman-spike --file some.cpp
./build/release/spike/codeman-spike --lsp            # spike/sample/main.cpp with clangd's diagnostics
./build/release/spike/codeman-spike --bench          # timings, then exit
./build/release/spike/codeman-spike --selftest dir   # drives the editor with SDL events, checks, screenshots
ctest --test-dir build/release
```

## Self-test (15 of 15 pass)

Clicking places the caret and focuses the editor; typing; Ctrl+Z and Ctrl+Y; Tab indents and keeps focus (the
document would otherwise move focus on Tab); Enter keeps indentation; Up; Shift+Home selects; IME composition shows
inline with an underline; IME commit replaces it; tree-sitter colors `return`, `0` and `int`; the mouse wheel scrolls.

## Benchmark (Linux arm64, Adreno 690, Release, vsync off, 1,000,000 lines / 22.8 MB)

| Measure | Result |
|---|---|
| Open to first frame (text shown) | 70 ms |
| Scrolling, 3 lines a frame | mean 1.14 ms, p99 2.1 ms per frame; the editor's own drawing 0.21 ms |
| Jumping somewhere new each frame (nothing cached) | mean 1.34 ms, p99 2.8 ms |
| Keystroke to frame done | mean 1.2 ms, p50 1.0 ms, p99 8.8 ms |
| Colors up to date after the last keystroke | 167 ms |
| First full parse, on a worker (colors appear after it) | 6.4 s |

Frame times are CPU time to submit and swap, not GPU completion.

## Findings

1. **RmlUi can host the editor.** A custom element that draws its own glyphs through RmlUi's font engine
   (`GenerateString`) and caches geometry per line is far inside the frame budget. No separate glyph atlas or render
   path is needed. This settles the Phase 0 question in PLAN.md.
2. **tree-sitter's incremental reparse isn't cheap on big files.** It grows with the file even when nothing changed:
   about 9 ms at 100k lines and 60 ms at 1M lines. Done on the UI thread, typing took 63 ms per key. **Decision:**
   parsing always runs on a worker. An edit shifts the current tree at once (so colors stay on their tokens), the
   worker reparses from a snapshot, and the new tree replaces the old one when it arrives. Typing went to 1 ms.
   `TextBuffer` stores text in blocks that never move, so snapshots are cheap and safe to read from another thread.
3. **The first parse of a huge file is slow** (6.4 s for 23 MB). The text shows at once, but colors lag. Phase 2:
   highlight the visible lines first (a parse limited with `ts_parser_set_included_ranges`, or a quick lexer) and/or
   turn syntax off for very large files, as the plan's large-file mode says.
4. **Highlight queries: the last pattern wins.** The current grammars list general patterns first
   (`(identifier) @variable`) and specific ones after, and C++'s query goes on top of C's. The first version took the
   first match and colored everything as a variable.
5. **Restarting SDL text input cancels an IME composition** (IBus on Linux). The editor must not call
   `ActivateKeyboard` while the IME is editing; it moves the candidate window only on its own caret moves. Without
   that, typing Chinese or Japanese would have lost every composition.
6. **Tab and the arrows** are handled by the document's default actions (focus navigation). The editor's listener
   stops those events, so they stay in the editor.
7. **Enter** reaches RmlUi twice from SDL: a key-down and a `"\n"` text input. The editor uses only the text input.
8. **Kit notes** (for Tm-UI-Kit-Cpp):
   - The rules checker reads any `ColourbPremultiplied name(...)` as a hard coded color, including function
     declarations and conversions of theme colors. A helper in the kit (say `tmui::Color::rml()`) would give apps one
     sanctioned way to turn theme colors into RmlUi colors, and the checker could allow it.
   - There's no text style for code. The editor uses `tm-numeric` (JetBrains Mono, 14dp on 20dp) at weight 400.
     A `tm-code` style, and a way for the user to pick the editor's size, belong in the kit's tokens.
   - Syntax colors are mapped onto the palette in code for now (keywords accent, strings success, numbers warning, and
     so on). They should become tokens in `tm-tokens.json` so each palette can tune them.
   - The kit's local checkout here (`../Tm-UI-Kit-Cpp`) is behind GitHub `main` and lacks `cmake/TmUiKit.cmake`, so
     builds download `v0.1.0` instead of using it. Pull it to work on both side by side.

## Still to check before closing Phase 0

- [ ] clangd: install it (`sudo apt install clangd-21`) and run `codeman-spike --lsp`; CI installs it on Linux
- [ ] CI green on all five targets (needs a GitHub remote for CodeMan)
- [ ] Windows x64 and arm64 on real machines: DX12 drawing, `--selftest`, `--bench`, and the `CreateProcess` path
      with clangd
- [ ] macOS: `--selftest`, `--bench`, clangd
- [ ] IME with a real input method (Pinyin, Mozc, Hangul) on each OS
- [ ] Mesa's software renderer timings (CI's Linux jobs report them)
