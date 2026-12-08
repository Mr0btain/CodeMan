# CodeMan extension SDK

For writing code extensions (Tier 2 in [docs/PLAN.md](../docs/PLAN.md)): WebAssembly components that CodeMan runs
in a sandbox each.

- `wit/extension.wit`: the API, a WIT package (`codeman:extension@0.1.0`). An extension targets its `extension`
  world: it imports `host` (log, messages, commands), `workspace` (the project's files, documents, edits, events)
  and `window` (status bar items, quick pick, input), and exports `activate`, `run-command` and `on-event`. With
  the permissions the user grants it, it also has `process` (running programs), `network` (HTTP requests) and
  `servers` (language servers and debug adapters it starts).
- `panels.md`: tool windows, the markup and data an extension fills them with, and their events.

Templates for Rust and C++ and the documentation come later in Phase 8. Until then, `tests/extensions/hello` is a
working extension in C, built by `tests/extensions/build.sh` with the [WASI SDK](https://github.com/WebAssembly/wasi-sdk)
(24 or newer, for `wasm32-wasip2`) and [wit-bindgen](https://github.com/bytecodealliance/wit-bindgen):

```sh
WASI_SDK=/opt/wasi-sdk WIT_BINDGEN=wit-bindgen tests/extensions/build.sh
```

A component goes in a pack folder beside its `codeman-extension.json`, which names it with `"main"` (see
[extensions/README.md](../extensions/README.md)), and the folder goes in `<data folder>/extensions/`.
