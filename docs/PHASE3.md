# Phase 3: Language framework, and C/C++ intelligence

Status: **the first part is in**. That part covers:

- **Language packs.** They load from the app and from your data folder. CodeMan's own `cpp` and `cmake` packs are
  built in.
- **Folding.** It comes from tree-sitter, with gutter markers and the IntelliJ shortcuts.
- **The Structure tool window.** It shows the open file's outline.

The LSP client, the Problems window and clangd are the next part. The self-test passes 56 of 56 checks on Linux, in
debug and release builds, and all the unit tests pass.

![Structure](phase3/structure.png)

![A collapsed function body](phase3/folded.png)

## What's here

| Path | What it is |
|---|---|
| `extensions/cpp`, `extensions/cmake` | The first-party packs: a manifest and query files each. See [extensions/README.md](../extensions/README.md) for the format |
| `src/ext/Packs` | The pack registry: it reads manifests, resolves grammars (built-in, or a shared library), and finds the language for a file |
| `src/syntax/Syntax` | Now runs three queries per language (highlights, folds and outline) instead of one |
| `src/app/StructureView` | The Structure tool window |
| `cmake/EmbedText.cmake` | `cm_embed_tree`, which builds the `extensions/` folder into the app |

## Language packs

- **What a pack is.** A Tier 1 pack is a folder with `codeman-extension.json` and query files, and no code. It adds
  languages, and for each language it gives:
  - the file extensions and file names it's for;
  - a tree-sitter grammar;
  - its highlights, folds and outline queries;
  - its comment, bracket and quote characters.
- **Where packs come from.** CodeMan's packs are built into the binary. At start, folders under
  `<data folder>/extensions/` load after them. A language with the same id replaces a built-in one, and its
  `filenames` and `extensions` take files over.
- **Grammars.**
  - `builtin:cpp` and `builtin:cmake` are linked in. tree-sitter-cmake v0.7.6 is new in this phase.
  - A pack can also name a shared library, `{ "library": ..., "symbol": ... }`, which is loaded with `dlopen` or
    `LoadLibrary`.
- **Errors.** A broken manifest, a missing query file or a grammar that won't load is reported in Notifications. The
  rest of the pack still loads.
- **Where the language comes from.** The status bar, comment toggling and highlighting now get the language from
  the packs. Any language with a grammar is highlighted, not only C++.
- **Queries.**
  - They're compiled once per language, and every tab shares them. C++'s highlights query takes about 25 ms to
    compile. Before, each new tab compiled it again.
  - The outline query compiles the first time the Structure window wants it, because it takes about 40 ms.
  - Captures starting with `_`, and `@spell` and `@nospell`, no longer color text.

## Folding

- **Where regions come from.** The pack's `folds` query marks them with `@fold`. For C++ that's:
  - blocks;
  - class and enum bodies;
  - namespaces;
  - initializer lists, and argument, parameter and template argument lists;
  - comments;
  - `#if` and `#ifdef` regions;
  - `case` bodies.
- **What a collapsed region hides.** The lines strictly between its first and last lines. The last line stays
  visible, so the closing `}` is still on screen. A `...` box follows the first line.
- **Gutter markers.** A triangle points down at each region that can fold, and right at a collapsed one. Click it to
  fold or unfold.
- **Commands** (Code menu and Find Action):

  | Command | Keys |
  |---|---|
  | Collapse | Ctrl+- |
  | Expand | Ctrl+= |
  | Collapse All | Ctrl+Shift+- |
  | Expand All | Ctrl+Shift+= |

- **Edits and the caret.**
  - Collapsed regions move with edits above them.
  - A region opens when an edit reaches into the lines it hides, or when a caret lands there.
  - Collapsing moves carets out of the hidden lines, to the end of the first line.
  - When the file is parsed again, a collapsed region stays collapsed if a region still starts on its line.
- **How it works.** A hidden line has zero rows in the editor's row map, the one soft wrap already used. The editor
  uses that map whenever wrap is on or something is collapsed. Scrolling, the caret, selections, search matches,
  diagnostics and the gutter all go through it, so they skip hidden lines without special cases.

## Structure

- **Opening it.** Alt+7 or the Structure button on the left bar opens it. It lists the active file's outline:
  - namespaces, classes, structs, unions, enums and concepts;
  - type aliases and macros;
  - functions and methods, including out-of-line ones (`Widget::draw`);
  - fields;
  - in CMake files: the project, options, targets, functions and macros.
- **Layout.** Items are indented by nesting. A letter badge shows each item's kind, and the keyword (`namespace`,
  `struct`) shows after its name.
- **Using it.**
  - Clicking an item puts the caret on its name.
  - As the caret moves, the item that holds it is selected.
- **Updates.** The list follows the file as you edit. While the window is open, background parses find the outline
  on the parse thread.

## Performance

These numbers come from the 1,000,000-line benchmark (`codeman --bench`), on a release build on Linux arm64:

| | Phase 2.5 | Now |
|---|---|---|
| Scrolling, mean frame | 1.42 ms | 1.35 to 1.45 ms |
| Editor drawing per frame | 0.62 ms | 0.45 to 0.56 ms |
| From opening the file to the first frame | 125 ms (130 on this run) | 135 to 139 ms |

The few extra milliseconds to the first frame come from compiling the folds query.

A first version cost 45 ms there, and lost a lot more after each edit. Measured on a 280,000-line file:

- finding the folds took 290 ms;
- finding the outline took 340 ms.

Both ran on the UI thread after every reparse. They now run on the parse thread, with the tree they belong to. A
result whose text has changed since is dropped, and the next parse brings a new one.

## Self-test (56 of 56 pass)

The Phase 2.5 checks pass. These checks are new:

- **C++ folding.**
  - A C++ file gets fold regions from the cpp pack.
  - Ctrl+- collapses the block around the caret, and the caret moves to the block's first line.
  - Typing on that line keeps the block collapsed.
  - Ctrl+= expands the block.
  - Collapse All folds every region.
  - Moving the caret into a collapsed region opens it.
- **Structure.**
  - Alt+7 shows the outline: `shapes › Point › x, y` and `area`.
  - Clicking an item goes to it.
  - The item at the caret is selected.
- **CMake.** `CMakeLists.txt` is CMake: it's highlighted, and its project and target show in Structure.

There are new unit tests (`tests/pack_tests.cpp`) for:

- the built-in packs and their queries;
- C++ folds and outline, CMake highlights, outline and folds;
- user packs that add a language, replace one or are broken;
- folds and outline found on the parse thread;
- the row map with hidden lines.

## Findings

1. **RmlUi's SDL backend has no key for `=`.** It maps `SDLK_PLUS`, which a US keyboard never sends, and not
   `SDLK_EQUALS`, so Ctrl+= couldn't reach the keymap. CodeMan installs an SDL event filter that turns `SDLK_EQUALS`
   into `SDLK_PLUS` before the event is queued. The fix belongs in the kit's event loop, or in RmlUi.
2. **Compiling tree-sitter queries is slow, and the cost grows with the patterns.** C++'s outline query has many
   alternatives for function declarators, and it takes 40 ms to compile. Compiled queries are read-only, so one
   per language is shared by every tab and thread.
3. **Running a query over a whole big file is slow too.** Folds and the outline take a third of a second each on a
   280,000-line file, so they run where the parse runs. Highlighting was already fine, because it queries only the
   lines on screen.
4. **A race at start.** When the Structure window first shows a file whose parse hasn't finished, it has nothing to
   list. That first parse started before the outline was wanted, so it brings none. The window now builds the list
   itself once the first tree arrives. The release self-test caught this; the debug build was slow enough to hide
   it.

## Still to do in Phase 3

- **tree-sitter indentation:** `indents` queries for Enter and reformatting lines.
- **The LSP client.** The client from Phase 0 still needs:
  - completion with snippets, hover and signature help;
  - diagnostics;
  - go to definition, declaration and type, and find usages;
  - rename and code actions;
  - formatting and inlay hints;
  - semantic tokens over tree-sitter's colors;
  - call and type hierarchies;
  - switching between header and source.
- **The Problems tool window,** and server status with restart in the status bar.
- **clangd setup:** find it on the system or download a pinned build, and show indexing progress. clangd isn't
  installed on the development machine yet.
- **Folding extras:**
  - keeping collapsed regions in the session;
  - folding imports and comment blocks by default;
  - keeping the caret out of hidden lines when it moves with Left and Right (it opens the region now).
- **A sticky scope header,** carried over from Phase 2.
- **A status-bar widget for the symbol at the caret,** which can now use the outline.
