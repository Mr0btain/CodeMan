# Phase 3: Language framework, and C/C++ intelligence

Status: **done**, in eight parts. What's left over is listed under [Still to do](#still-to-do-after-phase-3).

- **Part 1:**
  - **Language packs.** They load from the app and from your data folder. CodeMan's own `cpp` and `cmake` packs
    are built in.
  - **Folding.** It comes from tree-sitter, with gutter markers and the IntelliJ shortcuts.
  - **The Structure tool window.** It shows the open file's outline.
- **Part 2: clangd.**
  - Packs name language servers, and CodeMan finds and starts them.
  - Open files stay in sync with their server, sending each edit as an incremental change.
  - Diagnostics show in the editor and in a new Problems window.
  - Hover shows a popup. Go to definition (Ctrl+B, or Ctrl+click) has Back and Forward.
  - The status bar shows each server's state, with Restart.
- **Part 3: completion and parameter info.**
  - Completion pops up as you type a name or after `.`, `->` or `::`, and on Ctrl+Space. It filters as you type and
    shows each item's documentation beside it.
  - Snippets have tab stops.
  - Parameter info shows the call's signature with the current parameter marked.
- **Part 4: changing code.**
  - Rename (Shift+F6).
  - Find Usages (Alt+F7), in the Find window.
  - Reformat Code (Ctrl+Alt+L).
  - Quick fixes and refactorings on Alt+Enter.
  - Switch Header/Source.
  - Edits a server sends back.
- **Part 5: how code looks.**
  - Semantic highlighting from the server, over tree-sitter's colors.
  - Inlay hints: parameter names, deduced types and designators, drawn in the code.
- **Part 6: hierarchies.**
  - Call Hierarchy (Ctrl+Alt+H): callers or callees, opened a level at a time.
  - Type Hierarchy (Ctrl+H): subtypes or supertypes.
  - Both are in a new Hierarchy tool window.
- **Part 7: indentation from tree-sitter.**
  - Enter places the new line from the syntax tree.
  - Auto-Indent Lines (Ctrl+Alt+I).
  - Reformat Code indents files that no server formats.
- **Part 8: downloading clangd.**
  - When clangd isn't on the system, CodeMan offers a pinned build (23.1.0) from the status bar.
  - The download is checked against its SHA-256 and unpacked into the data folder.
  - clangd then starts.

The self-test passes 91 of 91 checks on Linux, in debug and release builds. Twenty-nine of those checks run
against the real clangd 21. All the unit tests pass.

![Structure](phase3/structure.png)

![A collapsed function body](phase3/folded.png)

![clangd's hover for a function](phase3/hover.png)

![Problems](phase3/problems.png)

![Completion after typing "ar"](phase3/completion.png)

![Parameter info after inserting the call](phase3/parameter-info.png)

![Find Usages in the Find window](phase3/usages.png)

![Alt+Enter on an unused include](phase3/actions.png)

![Inlay hints: a deduced type and a designator](phase3/inlay-hints.png)

![The callers of area in the Hierarchy window](phase3/call-hierarchy.png)

## What's here

| Path | What it is |
|---|---|
| `extensions/cpp`, `extensions/cmake` | The first-party packs: a manifest and query files each. See [extensions/README.md](../extensions/README.md) for the format |
| `src/ext/Packs` | The pack registry: it reads manifests, resolves grammars (built-in, or a shared library), and finds the language for a file |
| `src/syntax/Syntax` | Now runs three queries per language (highlights, folds and outline) instead of one |
| `src/app/StructureView` | The Structure tool window |
| `src/lsp/LspClient` | The LSP client: requests with results, errors and cancelling, incremental sync, progress, and noticing a server exit |
| `src/lsp/Positions.hpp` | Byte offsets to LSP positions and back, in UTF-8 or UTF-16 |
| `src/app/LanguageServers` | The servers for the open project: finding and starting them, keeping tabs in sync, diagnostics, restart |
| `src/app/ProblemsView` | The Problems tool window |
| `src/app/CodeInsight` | Hover and go to definition |
| `src/lsp/Completion` | Completion and signature help as data: parsing them, LSP snippets, and filtering and ordering items |
| `src/lsp/WorkspaceEdit` | Edits from servers as data: WorkspaceEdits, TextEdit lists, code actions, prepareRename |
| `src/app/Refactoring` | Rename, Find Usages, Reformat Code, context actions, Switch Header/Source, and applying servers' edits |
| `src/lsp/Semantic` | Semantic tokens and inlay hints as data: decoding, the legend, and token types as highlight names |
| `src/lsp/Hierarchy` | Call and type hierarchy items and calls as data |
| `src/app/HierarchyView` | The Hierarchy tool window: asking for a hierarchy, opening nodes, keys, going to a row's place |
| `extensions/*/queries/indents.scm` | Where lines go, for each pack's language |
| `src/ext/ServerInstall` | Downloading a server's pinned build: curl, the checksum, extracting, moving it into place |
| `src/core/Sha256`, `src/core/Zip` | SHA-256, and zip archives through miniz |
| `src/app/Annotations` | Asks for semantic tokens and inlay hints for the tabs on screen, and hands them to the editor |
| `src/app/CodeCompletion` | The completion and parameter info popups, their keys, and snippet tab stops |
| `src/ui/Markdown` | The markdown that servers write, turned into RML for the hover popup |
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

## Language servers (part 2)

- **Packs name the servers.** A pack's `languageServers` list says, for each server:
  - its command and the languages it serves;
  - the program names to look for (`clangd`, `clangd-21`, ...);
  - the folders to look in on each platform. A `*` in a folder stands for a version, and the newest is tried
    first, so `/usr/lib/llvm-*/bin` finds LLVM 21 before LLVM 18.
  - how to install it.

  The `cpp` pack names clangd, with `--background-index --header-insertion=never`.
- **Settings.** `lsp.<id>.enabled`, `lsp.<id>.path` and `lsp.<id>.args` turn a server off, pick its program, or
  add arguments. The path and the arguments are read from your user settings only. A project's
  `.codeman/settings.json` comes with whatever you cloned, and opening a project mustn't run a program it names.
- **Starting.** A server starts when the first file it serves opens in a project. If it can't be found, a
  notification says how to install it, and the status bar says "clangd: not found".
- **Sync.**
  - Tabs open, change, save and close in step with the server.
  - Each change goes over as an incremental `didChange`, with its range worked out as the edit happens. Changes
    made in one frame go together.
  - A file reloaded from disk is sent whole.
  - Renaming a file closes it under its old name and opens it under its new one.
- **Diagnostics.** The editor draws squiggles and scrollbar marks for them. The Problems tool window (Alt+6, bottom
  bar) lists them by file:
  - files with errors come first;
  - each file's problems are sorted by severity, then line;
  - clicking a problem goes to it.

  Its button gets a dot while there are errors.
- **Hover.**
  - When the mouse rests on a name for 600 ms, a popup shows the server's text for it. Ctrl+Q (F1 on macOS) shows
    it for the caret.
  - The popup is a plain element, so the editor keeps the keyboard. Any key, click or scroll closes it.
  - Markdown comes through, including headings, code, lists, rules and line breaks.
- **Go to definition.** Ctrl+B (Cmd+B), or Ctrl+click on a name. Back and Forward (Ctrl+Alt+Left and Right;
  Cmd+[ and Cmd+] on macOS) return through where you've been.
- **Status.**
  - The status bar shows the active file's server: `clangd`, `clangd: starting`, `not found`, `stopped` or
    `crashed`. Clicking it gives Restart and Stop.
  - The server's progress (clangd's indexing) shows in the progress area.
  - Code > Restart Language Server restarts every server.
  - A server that exits by itself is started again up to twice. After that it waits for Restart.
- **Shortcut change.** On Windows and Linux, Ctrl+Q is now Quick Documentation, as in IntelliJ, and Quit has no
  shortcut. macOS keeps Cmd+Q for Quit.

## Completion and parameter info (part 3)

- **When it pops up.**
  - When you type the first letter of a name.
  - After one of the server's trigger characters. For clangd those are `.`, `->`, `::`, `<`, `"` and `/`; clangd
    answers nothing for the ones that aren't really a member access or an include.
  - On Ctrl+Space (Basic Completion), with or without a name typed.
- **Filtering.** The popup filters as you type, with the fuzzy matching Go to File uses. Names that start exactly
  as typed come first, deprecated ones last; ties keep the server's order. When the server says its list was
  incomplete, typing more asks again. Moving the caret out of the name, or typing something that can't be part of
  one, closes it.
- **Keys.**
  - Up and Down choose, wrapping around. Page Up and Page Down jump.
  - Enter inserts. Tab inserts and replaces the rest of the name after the caret, as in IntelliJ.
  - Escape closes. A click on a row inserts it.

  The popup is a plain element, so the editor keeps focus. Its keys are taken before the editor sees them.
- **Inserting.**
  - The server's text edit is used when it gives one, stretched over whatever was typed since it answered.
  - Extra edits (an `#include`) go in with it, as one undo step.
- **Snippets.**
  - Snippet items, such as `area(${1:const Point &p})`, insert with their first placeholder selected.
  - Tab goes to the next placeholder, and the end ($0) is last.
  - The placeholders move with your edits. The session ends at the last one, on Escape, or when the caret leaves
    the inserted text.
  - Choices insert their first option. Variables are empty.
- **Documentation.** The chosen item's documentation shows beside the list. Items that come without it are
  resolved (`completionItem/resolve`) when chosen.
- **Parameter info.**
  - It shows after `(` or `,`, after inserting a call, and on Ctrl+Shift+Space.
  - It sits above the line, so completion below doesn't cover it.
  - The current parameter is bold. With overloads it shows `1/3`.
  - It follows the caret through the call and closes when the server says you've left it, or on Escape.
- **Shortcuts.** Ctrl+Space and Ctrl+Shift+Space on every platform. IntelliJ's Ctrl+P for parameter info is Go to
  File in CodeMan, as in VS Code.

## Changing code (part 4)

- **Applying a server's edits.** Every feature here ends in an edit from the server: a WorkspaceEdit or a TextEdit
  list.
  - Open files change in their editor, one undo step per file, and are left for you to save.
  - Files that aren't open are changed on disk, keeping their encoding and byte order mark.
  - Everything is checked first: a read-only tab, an unreadable file, or a request to create, rename or delete a
    file refuses the whole edit, so nothing is half done.
  - Edits that overlap are dropped. Inserts at the same place keep the server's order.
  - The same code answers `workspace/applyEdit`, which servers send after running a command (clangd's tweaks). The
    reply waits until the edit is applied.
- **Rename (Shift+F6).**
  - The server's `prepareRename` says whether it can be renamed and what it's called now.
  - A dialog asks for the new name, which must be an identifier.
  - The status bar reports how many places in how many files changed.
- **Find Usages (Alt+F7).** The references, the declaration included, open in the Find tool window under
  "Usages of area: 3 usages in 1 file", grouped by file, with each line and the name highlighted. Enter or a
  click goes to one.
- **Reformat Code (Ctrl+Alt+L, Cmd+Alt+L).**
  - It formats the file, or the selection when there is one, using the tab size and spaces setting.
  - clangd uses the project's `.clang-format`, or LLVM style without one.
  - If you type while the server works, the answer is thrown away instead of being applied to the wrong text.
- **Show Context Actions (Alt+Enter).**
  - CodeMan sends the problems on the selected lines with the request, so the server can offer their fixes.
  - Quick fixes come first, the preferred one at the top, then refactorings. Disabled ones show why.
  - Choosing one applies its edit, then runs its command.
  - Actions that come without either are resolved first (`codeAction/resolve`).
- **Switch Header/Source (Ctrl+Alt+Home; Ctrl+Cmd+Up on macOS).** clangd's `textDocument/switchSourceHeader`.
  Without a server, or if it doesn't know, CodeMan looks for a file with the same name and the other kind of
  extension beside it.

## Semantic highlighting and inlay hints (part 5)

- **When they're asked for.**
  - For the tab on screen in each split.
  - At once when a tab is first seen, then each time typing pauses for 250 ms.
  - An answer for text that has changed since is dropped and asked for again.
  - Until then, what's shown moves with your edits, and spans or hints an edit touched go away.
  - Files over 50,000 lines get neither: the answers get big, and they're decoded on the UI thread.
- **Semantic highlighting** (`textDocument/semanticTokens/full`).
  - Token types become highlight capture names, so tree-sitter's rules color both: a parameter is
    `variable.parameter`, a method `function.method`, a field `property`, an enum member or static constant
    `constant`, a macro `macro`.
  - clangd marks code an `#if` leaves out as `comment`, so it's drawn faint.
  - Operators, brackets and unknown types keep tree-sitter's color.
  - Parameters and macros got colors of their own: a touch of the accent and of the danger color.
- **Inlay hints** (`textDocument/inlayHint`).
  - Asked for the lines on screen and 100 on each side, and again when scrolling leaves them.
  - They're drawn in the muted text color on a faint chip, and push the rest of the line along.
  - The caret, clicks, selections, squiggles and search marks all account for them. A parameter name belongs to
    the argument after it, so a caret there shows after the hint; a type belongs to the name before it.
  - Clicking on a hint puts the caret where it sits.
  - They aren't shown while soft wrap is on. Wrapping works in cells of the file's own text; making it count hints
    too is left for later.
- **Settings.** `editor.semanticHighlighting` and `editor.inlayHints`, both on by default. Turning one off takes it
  away at once.

## Call and type hierarchies (part 6)

- **Call Hierarchy (Ctrl+Alt+H).** `textDocument/prepareCallHierarchy` at the caret, then
  `callHierarchy/incomingCalls` or `outgoingCalls`.
  - The function is the root, with its callers (or callees) under it.
  - A node's children are asked for the first time it opens. Right or its chevron opens it; Left closes it or goes to
    its parent.
  - A function that leads back to one above it is marked `recursive` and doesn't open.
  - Each row shows the file and line, and how many calls there are when there's more than one.
  - Enter or a double click goes to the row's place. For a caller that's its first call; otherwise the symbol.
- **Type Hierarchy (Ctrl+H).** `textDocument/prepareTypeHierarchy`, then `typeHierarchy/subtypes` or `supertypes`.
- **The Hierarchy tool window.** It's on the right.
  - Its header switches between Callers, Callees, Subtypes and Supertypes for the same symbol. Between calls and
    types, the server is asked again at the symbol's place.
  - Ctrl+Alt+H and Ctrl+H start in the mode used last for that kind.
  - Expanding stops at 5,000 nodes.
  - The tree isn't kept with the session.
- **Keys.** These are IntelliJ's keys, and they use Ctrl on macOS too, where Cmd+H hides the app.

## Indentation (part 7)

- **The `indents` query.** Each pack now has one, and packs from users can add their own. Its captures:
  - `@indent`: a node whose lines go one level in from the line it starts on.
  - `@outdent`: a token that, starting a line, takes it back to the block's level (`}`, `)`, `{`, `else`, `public:`).
  - `@indent.open`: a node that goes on after its last line, like a `case` after its label.
  - `@indent.ignore`: nodes whose lines are left alone (comments and strings).
- **How a line is placed.** CodeMan finds the innermost node that holds the line and starts on an earlier line.
  - If a sibling before the line starts its own line, the line lines up with that sibling.
  - Otherwise it's the indentation of the line the node starts on, one level more if that line has an `@indent` node.
  - Everything is relative to the lines around it, not counted from the file's top. So a file's own style carries
    on, such as namespaces that are indented or not.
  - A node whose last token the parser made up (the `;` it expected after `if (x)`) still holds the line, so Enter
    after `if (x)` goes one level in.
- **Enter** uses this when the tree is up to date. It falls back to the old rule, the line's indentation plus a
  level after an opening bracket, in these cases:
  - right after an edit, while the new parse is on its way;
  - in code broken badly enough to parse as an error;
  - inside comments and strings.
- **Shift+Enter and Ctrl+Alt+Enter** use it too.
- **Auto-Indent Lines (Ctrl+Alt+I).** Re-indents the lines holding a caret or selection, as one undo step. Each line
  sees the lines above it as already fixed. Empty lines stay empty.
- **Reformat Code (Ctrl+Alt+L)** indents the file, or the selected lines, when no language server formats it.
  CMake files get this now.

## Downloading clangd (part 8)

- **The pack names the build.** A server's `download` in its manifest gives:
  - the version;
  - the program's path inside the archive;
  - for each platform, the URL, SHA-256 and size.

  The cpp pack pins clangd 23.1.0 from github.com/clangd/clangd for Linux x86_64, macOS and Windows. Its checksums
  are the ones GitHub's release API gives.
- **The manifest is checked.**
  - URLs must be https (or `file://`, for local copies).
  - Checksums must be 64 hex digits.
  - The program must be a path inside the archive, and the version a plain name.

  A broken entry is reported like any pack error. A platform with no build (Linux on ARM, here) just isn't offered
  one.
- **Only when asked.** When clangd isn't found, the message says it can be downloaded. Its menu in the status bar
  then offers "Download clangd 23.1.0 (118 MB)", and so does the Download Language Server command. While it
  downloads, the status bar shows the percentage and the menu offers Cancel.
- **Installing.**
  - curl fetches the archive. It ships with Linux, macOS and Windows 10 and later. It follows https redirects only.
  - The SHA-256 is checked.
  - miniz extracts the archive beside the final folder. An entry naming a path outside it, or a symbolic link,
    fails the whole archive before anything is written.
  - The program is made executable.
  - The folder is moved to `<data folder>/servers/<id>/<version>`.
  - On any failure or a cancel, nothing is left behind. A half-done install is never found.
  - Then the server restarts and opens the tabs again.
- **Finding it.** The system's clangd is still looked for first: `lsp.clangd.path`, then PATH, then the usual
  install folders. The downloaded one comes last.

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

## Self-test (91 of 91 pass)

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
- **Indentation**, in `CMakeLists.txt`.
  - Enter inside an `if()` block goes one level in.
  - Ctrl+Alt+L, with no server to format the file, indents a line that lost its indentation.
  - Undo takes it all back.
- **Downloading a server.** A stand-in pack's server comes as a zip from a `file://` URL. Its program is a script
  that reads its input and never answers.
  - Opening one of its files shows the server missing, with a download offered and the command enabled.
  - Download Language Server installs it in the data folder and starts it.
- **clangd** (skipped, and said so, where clangd isn't installed).
  - clangd reports an undeclared name. It shows in the editor and in Problems.
  - Ctrl+Q shows clangd's documentation for the function at the caret.
  - Ctrl+B goes to the function's definition, and Ctrl+Alt+Left comes back.
  - Typing a fix clears the error, which shows the incremental change reached clangd intact.
  - Restart Language Server brings clangd back up with the file open again.
  - Typing `ar` pops up clangd's completions, with `area` first.
  - Enter inserts `area(const Point &p)` with the parameter selected.
  - Parameter info shows `area([const Point &p]) -> int`.
  - Typing over the parameter and pressing Tab leaves `area(p)`.
  - After `p.`, the members are offered.
  - Escape closes completion.
  - Parameter info closes outside the call.
  - Alt+F7 on `area` lists its definition and two calls in the Find window.
  - Renaming it changes all three, and one Ctrl+Z undoes that.
  - Alt+Enter on `shapes.cpp`'s unused `#include <vector>` offers clangd's fix first. Choosing it removes the line.
  - Ctrl+Alt+L turns `int   messy (  ){return 1;}` into `int messy() { return 1; }`.
  - Switch Header/Source opens `lsp_demo.h`.
  - An edit from a server to a file outside the project is refused, and the file is left alone.
  - clangd's semantic tokens mark `p` in `area(const Point &p)` as a parameter.
  - `auto q = area(p);` gets an `: int` hint after `q`, and the text after it moves along.
  - Turning `editor.inlayHints` off takes the hints away and puts the text back.
  - Ctrl+Alt+H on `area` opens the Hierarchy window with `area` and its callers, `main` and a new `twice`.
  - `twice`'s row goes to its call.
  - Callees of `area` is just `area`. Ctrl+Alt+H on `twice` then lists `area` once, for its two calls.
  - After typing `struct Square : Point`, Ctrl+H on `Point` shows `Square` under it.
  - Supertypes of `Point` is just `Point`.

There are new unit tests (`tests/pack_tests.cpp`) for:

- the built-in packs and their queries;
- C++ folds and outline, CMake highlights, outline and folds;
- user packs that add a language, replace one or are broken;
- folds and outline found on the parse thread;
- the row map with hidden lines;
- the LSP client against the stand-in server, which now keeps each document's text by applying the changes it gets:
  - incremental changes applied in order;
  - progress;
  - hover, and definitions as LocationLinks;
  - cancelling;
  - a server that crashes, which fails the requests still waiting;
- file URIs both ways;
- language servers from packs, including picking the newest of several versioned install folders;
- hover markdown to RML, including odd input a server could send;
- LSP snippets: tab stops, nested placeholders, choices, variables, escapes and broken snippets;
- completion lists: parsing, dropping malformed items, filtering and ordering, and resolve;
- signature help, with parameters as substrings or as offsets;
- language server programs and arguments taken from user settings only;
- workspace edits from `changes` and `documentChanges`, refusing file operations;
- LSP edits as sorted byte edits, with same-place inserts in order and overlaps dropped;
- code actions ordered with quick fixes and preferred ones first, bare Commands, disabled actions;
- prepareRename's three answers, and what counts as a name;
- a server's `workspace/applyEdit`, refused without a handler and answered from another thread with one;
- semantic tokens decoded from the relative format, refusing malformed data;
- token types and modifiers as capture names;
- inlay hints with label parts, and broken ones left out;
- hierarchy items, kept whole to send back, and incoming and outgoing calls with their call sites;
- Enter's indentation from the tree. The cases:
  - a block, opened and closed;
  - after a statement;
  - a body without braces, and the line after it;
  - a `case`;
  - after `public:`;
  - namespaces in both styles;
  - a brace on its own line;
  - a closer after the caret.
- the simple rule kept for comments and broken code;
- Auto-Indent over whole C++ and CMake files: blocks, `else`, continued calls, empty lines and block comments;
- the packs' indents queries compiling;
- SHA-256 against the standard test vectors, fed whole and in pieces;
- zip entry names that would reach outside their folder;
- extracting, with an archive holding `../evil.txt` refused before anything is written;
- installing from a `file://` URL: the files, the executable bit, being found, and leaving nothing behind after a
  checksum mismatch or a missing file;
- a pack's `download` entry: a build for this platform, none for another, and http URLs, escaping program paths and
  odd versions refused.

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

5. **clangd has no answer inside a broken expression.** In `return area(p) + missing;` hover and go to definition
   on `area` return null. clangd's error recovery doesn't keep a reference there. One statement over, they work. The
   first version of the self-test hovered there and failed, though CodeMan was sending the right request.
6. **Ctrl+Q was taken.** It was Quit on every platform. It's Quick Documentation on Windows and Linux now, as in
   IntelliJ.
7. **A project mustn't pick the program a language server runs.** `lsp.<id>.path` and `lsp.<id>.args` were read
   like any setting, so a cloned project's `.codeman/settings.json` could name a program to run when the project
   opened. They're read from user settings only now (`Settings::getFromUser`).
8. **A server's JSON can have the wrong types.** nlohmann::json throws when a field is the wrong type. On the reader
   thread that would end the app. Messages are now handled inside a try. Completion and signature parsing drop what
   they can't read, and a heading of only `#` no longer throws in the markdown converter.
9. **clangd's typo fixes are rare.** The first fix the self-test tried was "did you mean area?" for `aera(p)`.
   clangd reported `Use of undeclared identifier 'aera'` with no suggestion, so there was no fix to offer. The
   self-test uses the unused-include fix instead, which clangd always offers.
10. **A server's edit could write outside the project.** A rename that reached a system header, or a
    `workspace/applyEdit` a server sent unasked, would have been written to disk. Files that aren't open are now
    changed only inside the project folder, after resolving links. Open tabs still change, visibly and undoably.
11. **Quitting with a request on its way crashed.** The benchmark found it: at exit, a semantic tokens request was
    still out. Stopping clangd fails waiting requests on its reader thread, and the handler reached into
    `Annotations`, which had already been destroyed. Hover, completion and refactoring requests had the same
    problem. The workbench now stops the servers first. Their handlers find the objects still there, post their
    results, and those see the objects gone and do nothing.
12. **clangd takes functions with the same name for one symbol.** The sample project has a `main` in `main.cpp`,
    and the self-test's file has another. clangd lists the second one's calls with the first one's location, so
    going to that caller opened `main.cpp`. This is common in projects with several executables. Phase 4's
    `compile_commands.json` won't fix it: the two `main`s still share a symbol ID. The self-test uses a caller with a
    name of its own.
13. **Half-typed code often parses as an error.** tree-sitter-cpp gives `if (x)` with nothing after it a made-up
    `;`, which CodeMan uses. But `foo(a,` inside a function, and CMake's `if(A)` before its `endif()`, become ERROR
    nodes, and Enter falls back to the simple rule there. Smarter error recovery means reading what's inside an
    ERROR node; that's left for later.
14. **clangd's Linux build is x86_64 only.** github.com/clangd/clangd publishes no Linux ARM build, so on this
    machine there's nothing to offer. The self-test runs the download with a stand-in server. The real archive was
    checked by hand: the Windows one, over https, matched its checksum and extracted all 354 files with miniz. That
    run also found that progress read as a huge negative number before curl had written anything; that's fixed.

## Still to do after Phase 3

- **Indentation extras:**
  - re-indenting a line as `}` or `else` is typed on it;
  - guessing better inside ERROR nodes;
  - continuation indents of two levels, as IntelliJ uses.
- **More LSP features:**
  - completion extras: postfix and smart completion, and committing on characters like `(`;
  - go to declaration, type and implementation;
  - inlay hints with soft wrap on, and hints you can click (label parts with locations);
  - semantic token deltas (`semanticTokens/full/delta`) and ranges, for big files;
  - renaming files from a rename, and code actions that create files;
  - a type hierarchy that shows the supertypes above and the subtypes below together, as IntelliJ's does;
  - document and workspace symbols in Search Everywhere;
  - pull diagnostics.
- **Choosing a definition.** Go to definition with several results opens the first. It should offer a list.
- **clangd setup:**
  - per-project `.clangd` settings and flags wait for Phase 4's `compile_commands.json`;
  - newer pinned builds are picked up by changing the pack's version, and old ones aren't removed yet.
- **Folding extras:**
  - keeping collapsed regions in the session;
  - folding imports and comment blocks by default;
  - keeping the caret out of hidden lines when it moves with Left and Right (it opens the region now).
- **A sticky scope header,** carried over from Phase 2.
- **A status-bar widget for the symbol at the caret,** which can now use the outline.
