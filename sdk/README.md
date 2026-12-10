# CodeMan extension SDK

For adding to CodeMan from outside: languages, and code that runs in a sandbox. Start with
[GUIDE.md](GUIDE.md).

- `GUIDE.md`: writing a language pack and a code extension, building, trying and sharing them.
- `templates/cpp` and `templates/rust`: a working code extension in each (Word Count), to copy and change. Each
  builds into a pack folder with `extension.wasm` beside its `codeman-extension.json`.
- `samples/zig`: a language pack for Zig, with a tree-sitter grammar built to WebAssembly and the script that
  builds it.
- `wit/extension.wit`: the API, a WIT package (`codeman:extension@0.1.0`). An extension targets its `extension`
  world: it imports `host` (log, messages, commands), `workspace` (the project's files, documents, edits, events)
  and `window` (status bar items, quick pick, input, tool windows), and exports `activate`, `run-command`,
  `on-event` and `on-panel-event`. With the permissions the user grants it, it also has `process` (running
  programs), `network` (HTTP requests) and `servers` (language servers and debug adapters it starts).
- `panels.md`: tool windows, the markup and data an extension fills them with, and their events.

The manifest's format is in [extensions/README.md](../extensions/README.md), and how the host works in
[docs/DEVELOPING.md](../docs/DEVELOPING.md).
