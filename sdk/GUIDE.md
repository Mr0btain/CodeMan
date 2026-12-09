# Writing a CodeMan extension

An extension is a **pack**: a folder with a `codeman-extension.json` manifest. What's in the folder decides what it
can do.

- **A language pack** has no code. Its manifest names languages (the files they're for, comment and bracket
  characters), and it brings a tree-sitter grammar and query files for highlighting, folding, the Structure window
  and indentation. It can also name language servers, debug adapters and build tools for CodeMan to find or
  download. [samples/zig](samples/zig) is one.
- **A code extension** adds a WebAssembly component (`"main": "extension.wasm"`) for what a manifest can't say:
  commands, reacting to edits and saves, the status bar, asking the user things, tool windows, and with the user's
  permission, running programs, making HTTP requests and starting language servers. [templates/cpp](templates/cpp)
  and [templates/rust](templates/rust) are one each.

A pack can be both. The manifest's whole format is in [extensions/README.md](../extensions/README.md).

## A language pack

1. **The grammar.** Most languages have a tree-sitter grammar already: search GitHub for `tree-sitter-<language>`,
   and prefer [tree-sitter-grammars](https://github.com/tree-sitter-grammars) and
   [tree-sitter](https://github.com/tree-sitter). Build it to WebAssembly with the
   [WASI SDK](https://github.com/WebAssembly/wasi-sdk), as [samples/zig/build-grammar.sh](samples/zig/build-grammar.sh)
   does. From the grammar's `src/` folder:

   ```sh
   $WASI_SDK/bin/clang --target=wasm32-wasip1 -fPIC -shared -Os -fno-exceptions -fvisibility=hidden -nostdlib \
       -Wl,--export=tree_sitter_<name> -Wl,--allow-undefined -Wl,--no-entry \
       -I . -o tree-sitter-<name>.wasm parser.c scanner.c   # scanner.c only if there is one
   ```

   `tree-sitter build --wasm` from tree-sitter's CLI makes the same file. A grammar built for tree-sitter 0.20 or
   newer (language ABI 13 to 15) works. A `.wasm` grammar is one file for every platform, and its code runs in a
   sandbox. A native library (`{ "library": ..., "symbol": ... }`) works too, but needs a build for each platform,
   runs with all of CodeMan's rights, and is shown as such when the pack is installed.

2. **The manifest:**

   ```json
   {
       "id": "zig", "name": "Zig", "version": "0.1.0",
       "languages": [{
           "id": "zig", "name": "Zig", "extensions": [".zig", ".zon"],
           "grammar": { "wasm": "grammar/tree-sitter-zig.wasm", "name": "zig" },
           "queries": { "highlights": ["queries/highlights.scm"], "folds": ["queries/folds.scm"],
                        "outline": ["queries/outline.scm"], "indents": ["queries/indents.scm"] },
           "lineComment": "//", "brackets": "()[]{}", "quotes": "\"'"
       }]
   }
   ```

3. **The queries.** A grammar's repository usually has `queries/highlights.scm`, and often `folds.scm`: they work
   as they are, as CodeMan uses the common capture names (`@keyword`, `@function.call`, `@type.builtin`, ...).
   `#lua-match?` is taken as `#match?`, an ECMAScript regular expression, so a Lua pattern with `%` classes needs
   rewriting (`%d` as `[0-9]`); `#set!` is ignored. The Structure window's `outline.scm` and
   `indents.scm` use CodeMan's own captures: see the comments at the top of
   [extensions/cpp/queries/outline.scm](../extensions/cpp/queries/outline.scm) and
   [indents.scm](../extensions/cpp/queries/indents.scm), and the Zig sample's for a short example. To find the node
   names to match, read the grammar's `grammar.js`, or its `src/node-types.json`.

4. **Try it**: put the folder in `<data folder>/extensions/` (or **Install > From Folder…** in the Extensions
   window), and restart CodeMan. Problems with the manifest, the grammar or a query are in the Extensions window's
   log and in a message: a query that doesn't compile is named with its file, line and column, and left out.

## A code extension

### Start from a template

Copy [templates/cpp](templates/cpp) or [templates/rust](templates/rust) somewhere of your own. Each is a working
extension, Word Count: the focused document's words in the status bar, kept up to date as it changes, and a Count
Words command (Tools menu, Ctrl+Alt+W) for the selection. Rename it in `codeman-extension.json`: the `id`, and
each command's id, which must start with it and a dot.

Each template has its own copy of the API, `wit/extension.wit`. When a new CodeMan changes the API, copy
[wit/extension.wit](wit/extension.wit) over it.

**C++** needs the [WASI SDK](https://github.com/WebAssembly/wasi-sdk) (24 or newer) and
[wit-bindgen](https://github.com/bytecodealliance/wit-bindgen) (0.64 or newer) on PATH:

```sh
cmake -B build -DCMAKE_TOOLCHAIN_FILE=$WASI_SDK/share/cmake/wasi-sdk-p2.cmake
cmake --build build      # makes extension.wasm beside the manifest
```

The bindings are made from `wit/` as it builds, with wit-bindgen's C++ generator: C++23, with `std::expected` for
results, `std::optional`, `std::variant` for events, and `wit::string` (`get_view()`, `to_string()`,
`wit::string::from_view()`) for strings CodeMan gives or takes.

**Rust** needs the `wasm32-wasip2` target (`rustup target add wasm32-wasip2`):

```sh
cargo build --release --target wasm32-wasip2
cp target/wasm32-wasip2/release/wordcount.wasm extension.wasm
```

The bindings are made by the `wit-bindgen` crate's `generate!` macro, as it compiles: a `Guest` trait to implement,
and a module for each interface (`codeman::extension::workspace::read_file`, ...).

Any language that makes a component for WASI 0.2 works the same way, with its own bindings for `wit/`: C (see
`tests/extensions/hello`), Go, C#, MoonBit and others.

### Try it

Install the folder from the Extensions window (**Install > From Folder…**). It starts at once: its log, and its
stdout and stderr, are in the Extensions window. After building again, **Restart Extensions** (in that window's
header, the Tools menu, and Find Action) loads every code extension's component again; reinstall if the manifest
changed.

### What CodeMan calls

| Export | When |
| --- | --- |
| `activate()` | Once, after it loads. An error stops it, and the user sees the message. |
| `run-command(id)` | One of its commands ran: from a menu, its key, Find Action, a status bar item, or `execute-command`. An error is shown. |
| `on-event(event)` | Something it subscribed to happened. |
| `on-panel-event(panel, name, value)` | Something happened in one of its tool windows. |

Every call comes on the extension's own thread, one at a time, so it needs no locks. The UI never waits for it.

### What it can ask of CodeMan

The full API, with each function's rules, is in [wit/extension.wit](wit/extension.wit). In short:

- **host**: `log`; `show-message` (a snackbar, kept in Notifications); `register-command` for commands not in the
  manifest; `execute-command`; `granted`.
- **workspace**: the project's `root`; `read-file` (an open document's text, saved or not), `write-file`,
  `list-dir`; `documents`, `current-selection`, `open`, `apply-edits` (one undo step); `subscribe` to `opened`,
  `saved`, `changed`, `closed` and `project` events.
- **window**: `set-status` (a status bar item that can run a command); `quick-pick` and `input`, which wait for the
  user; `set-panel` and `update-panel` for tool windows, whose markup is CodeMan's own components (see
  [panels.md](panels.md)).
- **process**, **network** and **servers**: running programs, HTTP requests, and starting language servers and
  debug adapters. Each needs a permission the user grants.

Positions are lines and columns from 0, and a column counts bytes of UTF-8. Paths are absolute, with `/`.

### The manifest

```json
{
    "id": "wordcount", "name": "Word Count", "version": "0.1.0",
    "description": "What it does, shown in the Extensions window",
    "main": "extension.wasm",
    "commands": [{ "id": "wordcount.count", "title": "Count Words", "key": "Ctrl+Alt+W", "menu": "tools" }],
    "permissions": [],
    "toolWindows": []
}
```

Commands in the manifest are in menus, the keymap and Find Action before the extension starts. A key someone
already uses stays theirs. Ask only for the permissions it needs (`files`, `process`, `network`, `commands`): the
user sees each, with what it allows, before it starts, and can change them later with Extension Permissions in the
Tools menu.

### Its sandbox

- **Its own memory**, at most 64 MB: past that, an allocation fails, as it would when out of memory.
- **2 seconds for each call**, not counting time spent waiting for the user or for CodeMan. Longer work should be
  split up, or run as a program with the `process` permission. A call that runs too long, or a trap (a panic, an
  out-of-bounds access), stops the extension, and the user is told why. Restart Extensions starts it again.
- **WASI with nothing in it**: no files, network, environment or arguments, only clocks and random numbers. It
  reaches the project through `workspace`, and the rest through the permissions.
- **Files**: only inside the project, and never the ones the build or git run by themselves (`CMakeLists.txt`,
  `.git`, Gradle and Maven files, build folders, ...), unless the user granted `files`.
- **Commands**: its own, and the ones that show, find, move or edit in the editors, unless granted `commands`.
- **At most 1,000 things sent from one call** (log lines, messages, status items, ...), then a note that the rest
  were dropped.
- **Events are merged**: a document that changes several times while the extension is busy comes as one `changed`.

### Sharing it

Zip the folder as a `.cmx` (`cd my-extension/.. && zip -r my-extension.cmx my-extension`), with the built
`extension.wasm` and without the build folders, or put it in a git repository with the `.wasm` committed: the
Extensions window installs from either, and Update installs again from the same place.
