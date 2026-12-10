# Extensions

C, C++, CMake, Java and Kotlin are built in. Extensions add other languages and features. There are two kinds:

- **Language packs** hold only data: which files a language is for, a grammar for highlighting, folding and the
  Structure window, and the language server CodeMan should start for it.
- **Code extensions** also bring a small WebAssembly program, for commands, status-bar items, tool windows and
  reacting to edits. They run in a sandbox: their own memory, a time limit on each call, no files outside the
  project, and nothing else unless you allow it.

## Installing one

**Tools > Install Extension…**, or **Install** in the **Extensions** window, takes an extension from:

- **a folder** with a `codeman-extension.json` in it,
- **a `.cmx` archive** (a zipped extension folder), or
- **a git URL** (`https://`, `ssh://`, or `user@host:path`), which CodeMan clones with git.

Before installing, CodeMan shows what the extension is, where it came from, and what it will ask to do. If it brings
programs that run outside the sandbox (a language server, a debugger), it says so plainly: those can do anything you
can. Install extensions only from people you trust.

A code extension starts at once. Languages, servers and debug adapters come in when CodeMan restarts.

## Permissions

A code extension that needs more than its sandbox, such as running a program, making HTTP requests or writing a
build file, asks when it starts, and waits for **Allow** or **Don't Allow**. **Tools > Extension Permissions…**
changes your answers later. Only your own settings hold them: a project's settings can't grant an extension
anything.

## Managing them

The **Extensions** window (**Tools** menu) lists what's installed and what's built in, and what's wrong with any
that didn't load. From there you can turn one off or on, **Update** it (from the folder, archive or repository it
came from), or **Remove** it. **Tools > Restart Extensions** restarts the code extensions, for one that stopped.

Installed extensions are in `extensions/` in the [data folder](getting-started.md#where-codeman-keeps-things).

## Writing one

The SDK has everything you need to write one:

- [sdk/GUIDE.md](../../sdk/GUIDE.md): writing a language pack, and a code extension from a template, trying it, and
  sharing it.
- [extensions/README.md](../../extensions/README.md): the whole manifest format.
- [sdk/templates](../../sdk/templates): a code extension to start from, in C++ or Rust.
- [sdk/samples/zig](../../sdk/samples/zig): a language pack for Zig, with its grammar built to WebAssembly.
