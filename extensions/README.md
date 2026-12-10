# First-party packs

CodeMan's own language support, written as data-only packs (see [docs/DEVELOPING.md](../docs/DEVELOPING.md)): a folder with a
`codeman-extension.json` manifest and query files, and no code. They're built into the app. Packs of the same form in
`<data folder>/extensions/` load at start and can add languages or replace these.

The highlight and fold queries come from the grammars' own repositories, under the MIT license:

- `cpp/queries/highlights-c.scm`: [tree-sitter-c](https://github.com/tree-sitter/tree-sitter-c) v0.24.1
- `cpp/queries/highlights-cpp.scm`: [tree-sitter-cpp](https://github.com/tree-sitter/tree-sitter-cpp) v0.23.4
- `cmake/queries/highlights.scm` and `folds.scm`: [tree-sitter-cmake](https://github.com/uyha/tree-sitter-cmake)
  v0.7.6, with its two `#lua-match?` patterns rewritten as `#match?`

The outline and indents queries, and the C++ folds, are CodeMan's own.

## The manifest

```json
{
    "id": "cpp", "name": "C and C++", "version": "0.1.0",
    "languages": [{
        "id": "cpp", "name": "C++",
        "extensions": [".cpp", ".h"], "filenames": ["CMakeLists.txt"],
        "grammar": "builtin:cpp",
        "queries": { "highlights": ["queries/highlights.scm"], "folds": ["queries/folds.scm"], "outline": ["queries/outline.scm"] },
        "lineComment": "//", "blockComment": ["/*", "*/"], "brackets": "()[]{}", "quotes": "\"'"
    }]
}
```

- `grammar`: `builtin:<name>` for one built into CodeMan (`cpp`, `cmake`), or
  `{ "library": "grammars/libtree-sitter-x.so", "symbol": "tree_sitter_x" }` for a grammar built as a shared
  library. The library's path is relative to the pack. On Windows it's a `.dll`, and on macOS a `.dylib`.
  Or `{ "wasm": "grammar/tree-sitter-x.wasm", "name": "x" }` for one built to WebAssembly, which works on every
  platform and runs in a sandbox (see [sdk/samples/zig](../sdk/samples/zig), and building one in
  [sdk/GUIDE.md](../sdk/GUIDE.md#a-language-pack)). `name` is the grammar's (its function is `tree_sitter_<name>`),
  the language's `id` if left out; the `.wasm` must be in the pack's folder. Prefer this to a library.
- `queries`: each kind takes one or more files, joined in order.
  - `highlights` uses tree-sitter's capture names (`@keyword`, `@function.call`, ...). Captures starting with `_`
    are for predicates only.
  - `folds` marks regions with `@fold`.
  - `outline` marks items with `@item.<kind>`, their `@name` and an optional `@context`.
  - `indents` places new lines, and lines re-indented with Ctrl+Alt+I. A line goes where the innermost node holding
    it, and starting on an earlier line, puts it:
    - `@indent`: the node's lines go one level in from the line it starts on. Several starting on one line count once.
    - `@outdent`: a line starting with this goes back to the holding node's level (`}`, `else`).
    - `@indent.open`: the node goes on after its last line (`case 1:`).
    - `@indent.ignore`: lines inside it are left alone (comments, strings).

    A line with a sibling before it on its own line lines up with that sibling instead, so a file's own style carries
    on. Without an `indents` query, Enter keeps the line's indentation and adds a level after an opening bracket.
- Predicates: `#eq?`, `#match?` (ECMAScript regular expressions), `#any-of?` and their `#not-` forms.
- `languageIds` (optional): the LSP `languageId` for some extensions, where it isn't the language's `id`
  (`{ ".c": "c" }`).

## Language servers

```json
"languageServers": [{
    "id": "clangd", "name": "clangd", "languages": ["cpp"],
    "command": ["clangd", "--background-index"],
    "find": ["clangd", "clangd-21"],
    "searchPaths": { "linux": ["/usr/lib/llvm-*/bin"], "macos": ["/opt/homebrew/opt/llvm/bin"], "windows": ["C:/Program Files/LLVM/bin"] },
    "initializationOptions": {}, "settings": {},
    "install": "How to get it, shown when it isn't found"
}]
```

- `command`: the program and its arguments. The program is found by:
  1. the `lsp.<id>.path` setting;
  2. the names in `find`, on PATH;
  3. those names in `searchPaths` for this platform. A `*` in a folder matches any name, newest first.
- `languages`: the language ids it serves. The last pack loaded wins a language.
- `settings`: answers `workspace/configuration`, by section.
- Users can add arguments with `lsp.<id>.args`, and turn a server off with `lsp.<id>.enabled`.
- `download` (optional): a pinned build CodeMan offers when the program isn't found, checked and unpacked into the
  data folder:

  ```json
  "download": { "version": "23.1.0", "program": "clangd_23.1.0/bin/clangd",
                "files": { "linux-x86_64": { "url": "https://…", "sha256": "…", "size": 117949007 } } }
  ```

  The keys are `linux`, `macos` and `windows`, with `-x86_64` or `-arm64` for one architecture (that wins). URLs must
  be https; archives are zips; `program` is a path inside the archive, without `.exe`.

## Debug adapters

```json
"debugAdapters": [{
    "id": "codelldb", "name": "CodeLLDB", "languages": ["cpp"],
    "download": { "version": "1.12.3", "program": "extension/adapter/codelldb", "files": { … } }
}]
```

- A debug adapter CodeMan can download when the system has none, in the `download` form above. It goes beside the
  language servers, in `<data folder>/servers/<id>/<version>`.
- For now the debugger only knows how to start CodeLLDB (`codelldb`) this way; gdb and lldb-dap are found on the system.

## Build tools

```json
"buildTools": [{
    "id": "gradle", "name": "Gradle",
    "download": { "version": "9.9.3", "program": "gradle-9.9.3/bin/gradle",
                  "windowsProgram": "gradle-9.9.3/bin/gradle.bat", "files": { "any": { … } } }
}]
```

- A build tool CodeMan downloads when a project's build has no wrapper and the system has none, in the `download`
  form above; `windowsProgram`, if given, is the launcher on Windows (a script, not an `.exe`). It goes beside the
  language servers.
- For now CodeMan runs `gradle` and `maven` this way, for Gradle and Maven builds. The java pack offers both.

## Code extensions

A pack can also carry code: a WebAssembly component that targets the `extension` world in
[sdk/wit/extension.wit](../sdk/wit/extension.wit). The manifest names it with `main`:

```json
{ "id": "hello", "name": "Hello", "version": "1.0.0", "main": "hello.wasm" }
```

- `main` is a `.wasm` path inside the pack's folder. Only packs in a folder can have one, not built-in ones.
- At start, after the packs load, each one with a `main` starts in a sandbox of its own: its own thread and memory
  (64 MB at most), WASI with no files, network or environment, and 2 s for each call into it. A trap or a call
  that runs too long stops it; Restart Extensions in the Extensions window starts it again.
- Its log, stdout and stderr go to the Extensions window.
- `commands` lists its commands, so they're in Find Action, the keymap and menus before it starts:

  ```json
  "commands": [{ "id": "hello.greet", "title": "Say Hello", "key": "Ctrl+Alt+H", "menu": "tools" }]
  ```

  Each `id` starts with the pack's id and a dot. `key` and `menu` are optional; menus are `file`, `edit`,
  `selection`, `view`, `navigate`, `code`, `build`, `run`, `git`, `tools` and `help`. Running one calls the
  extension's `run-command`.
- What it can reach is in the WIT: the project's files (only inside the project, and never writing the files the
  build and git act on), open documents and edits, events, the status bar, quick pick and input. It can run its own
  commands and a few that only show, find, move or edit in the editors.
- `permissions` asks for more, which the user allows or not, once, before it starts:

  ```json
  "permissions": ["files", "process", "network", "commands"]
  ```

  `files` is any file the user can reach, `process` runs programs and starts language servers and debug adapters,
  `network` makes HTTP requests, and `commands` runs any command. Ask only for what it needs: each is shown to the
  user with what it allows. They're changed later with Extension Permissions, in the Tools menu.
- `toolWindows` declares its tool windows, which it fills with markup and data (see
  [sdk/panels.md](../sdk/panels.md)):

  ```json
  "toolWindows": [{ "id": "hello.panel", "title": "Hello", "icon": "info", "dock": "right" }]
  ```
- `extensions.<id>.enabled: false` in the user's settings (not a project's) turns it off: Turn Off in the Extensions
  window writes it.

See [sdk/GUIDE.md](../sdk/GUIDE.md) for writing one, with templates for C++ and Rust, and
[docs/DEVELOPING.md](../docs/DEVELOPING.md) for how it works.

## Installing

The Extensions window's Installed view lists the packs in `<data folder>/extensions/` and the built-in ones, with
what's wrong with each. **Install** takes a pack from:

- **a folder**, which is copied (not its `.git`);
- **a `.cmx` archive**: a zip with the pack at its top, or in the one folder in it
  (`cd my-pack/.. && zip -r my-pack.cmx my-pack`);
- **a git URL**: `https://`, `ssh://` or `user@host:path`, cloned with git (depth 1, no submodules, no prompts). Leave
  passwords and tokens out of the URL: git asks your credential helper.

CodeMan copies it in beside the others and checks its manifest without loading anything, then says what it is, what
it'll ask to do, and what it brings that runs outside the sandbox (grammar libraries, language servers, debug
adapters), before it's installed. A pack can't hold symbolic links or more than 20,000 files or 512 MB, and its id
must be lowercase letters, digits, `.`, `-` and `_`. Installing a pack with the id of one installed replaces it.

A code extension starts at once, and goes at once when it's turned off or removed. Languages, servers and debug
adapters are read when CodeMan starts, so a pack with those waits for a restart, and the list says so. **Update**
installs it again from where it came from (kept in `.codeman-origin.json` in its folder). What a pack was allowed to
do is forgotten when it's removed, or replaced by one from somewhere else.
