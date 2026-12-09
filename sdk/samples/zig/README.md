# Zig

A language pack for [Zig](https://ziglang.org), a language CodeMan has no support for of its own. It shows that one
can be added from outside: highlighting, folding, the Structure window and indentation, with no code in CodeMan for
it, and a grammar that's one file for every platform.

Install it with **Install** in the Extensions window (from this folder), then restart CodeMan.

- `grammar/tree-sitter-zig.wasm`: the grammar, built to WebAssembly from
  [tree-sitter-zig](https://github.com/tree-sitter-grammars/tree-sitter-zig) v1.1.2 (MIT) by `build-grammar.sh`.
- `queries/highlights.scm` and `folds.scm`: from tree-sitter-zig v1.1.2 (MIT), as they are.
- `queries/outline.scm` and `indents.scm`: CodeMan's own.

See [the guide](../../GUIDE.md#a-language-pack) for making a pack like this for another language.
