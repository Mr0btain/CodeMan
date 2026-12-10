# Settings

**File > Settings…** (`Ctrl+Alt+S`, macOS `Alt+Cmd+S`) has the common ones in four pages: **Appearance** (colors,
light or dark, the size of everything, how the uses of a symbol are marked), **Editor** (font, tab size, what the
editor shows), **Files** (saving) and **Keymap** (see [Shortcuts](keymap.md#changing-a-shortcut)). Everything else is
in **`settings.json`**, which **File > Open settings.json** opens
in the editor. Saving it applies it at once.

`settings.json` is JSON with comments (`//` and `/* */`) and trailing commas allowed. A setting's name is a dotted
path, and either way of writing it works:

```jsonc
{
    "editor": { "tabSize": 2 },
    "files.autoSave": "off"
}
```

**Help > Show Default Settings** shows every default with a comment saying what it does.

## Your settings and a project's

There are three layers, and the higher one wins: CodeMan's defaults, then your own `settings.json` (in the
[data folder](getting-started.md#where-codeman-keeps-things)), then the project's `.codeman/settings.json`, which can
set a project's tab size or excluded files, say.

A project's settings come with whatever you cloned, so they can't choose programs to run, downloads, extension
permissions or shortcuts. The settings below marked **yours only** are read from your own `settings.json`, and a
project's value for them is ignored.

## Every setting

### Look

| Setting | Default | |
|---|---|---|
| `theme.palette` | `"bench"` | The colors: `"bench"`, `"copper"` or `"mono"` |
| `theme.dark` | `true` | Dark or light |
| `workbench.compact` | `false` | Panels edge to edge, without the gaps and rounded corners |
| `workbench.mainMenu` | `"auto"` | `"menuBar"`, `"button"` (one ☰ button), or `"auto"`: the button, but a menu bar on macOS |
| `workbench.scale` | `1.0` | The size of everything, from `0.8` to `1.6`, on top of the display's own scale. Takes effect at the next start. **Yours only** |

### The editor

| Setting | Default | |
|---|---|---|
| `editor.tabSize` | `4` | Spaces a tab stands for |
| `editor.insertSpaces` | `true` | Whether the Tab key inserts spaces |
| `editor.softWrap` | `false` | Wrap long lines at the window's edge |
| `editor.softWrapFiles` | `[]` | Files to soft-wrap anyway, by name or pattern: `["*.md", "*.txt"]` |
| `editor.inlayHints` | `true` | Parameter names and deduced types from the language server, in the code |
| `editor.semanticHighlighting` | `true` | Colors from the language server where it knows more than the syntax |
| `editor.font` | | The settings below, for the editor's font |
| `editor.font.family` | `""` | A monospace font installed on this computer, by name (`"Fira Code"`), or a `.ttf` or `.otf` file's full path. Empty is CodeMan's own, JetBrains Mono. **Yours only** |
| `editor.font.size` | `0` | The font's size (`0`: 14) |
| `editor.font.lineHeight` | `0` | The line height, as a multiple of the size, like `1.5` (`0`: CodeMan's) |
| `editor.lineNumbers` | `true` | Line numbers in the gutter |
| `editor.showWhitespace` | `false` | A dot for each space and a line for each tab |
| `editor.indentGuides` | `true` | Faint lines at each indent level |
| `editor.highlightCurrentLine` | `true` | A faint band on the caret's line |
| `editor.caretBlink` | `true` | The caret blinks |
| `editor.autoCloseBrackets` | `true` | Typing `(`, `[`, `{`, `"` or `'` adds the closing one |
| `editor.occurrences` | | The settings below, for marking every use of the symbol at the caret |
| `editor.occurrences.enabled` | `true` | Clicking on a name marks its other uses: the language server's answer, or the same word on screen. Selecting text marks the same text |
| `editor.occurrences.color` | `"grey"` | `"grey"`, `"accent"`, `"yellow"`, `"green"`, `"red"` (the theme's colors), or your own `"#rrggbb"` |
| `editor.occurrences.opacity` | `0.16` | How strong the mark is, from `0` to `1` |

### Files

| Setting | Default | |
|---|---|---|
| `files.exclude` | `.git`, `build`, `node_modules`, … | Folders and files left out of the Project window and Go to File: names, or patterns with `*` |
| `files.autoSave` | `"afterDelayAndFocusLoss"` | When files save themselves: `"afterDelayAndFocusLoss"`, `"afterDelay"`, `"onFocusLoss"`, or `"off"` (only by hand) |
| `files.autoSaveDelay` | `15` | The pause, in seconds, before saving |
| `files.largeFileMB` | `20` | Past this size, a file opens without highlighting or soft wrap |
| `files.readOnlyMB` | `200` | Past this size, a file opens read-only |
| `files.trimTrailingWhitespace` | `false` | On save, spaces and tabs at the ends of lines go (not on the caret's line, and not in Markdown) |
| `files.insertFinalNewline` | `false` | On save, the file ends with a line break |
| `search.useGitIgnore` | `true` | Find in Files skips what `.gitignore` ignores |

### Language servers

`lsp.<id>` configures a language server: `clangd` (C and C++), `jdtls` (Java) or `kotlin-lsp` (Kotlin), or one an
extension adds. The default is `"lsp": { "clangd": { "enabled": true, "path": "", "args": [] } }`.

| Setting | Default | |
|---|---|---|
| `lsp.clangd` | | The settings below, for clangd |
| `lsp.<id>.enabled` | `true` | Off: the server doesn't start |
| `lsp.<id>.path` | `""` | The program (empty: look for it, then download it). **Yours only** |
| `lsp.<id>.args` | `[]` | Arguments added to the ones CodeMan passes. **Yours only** |
| `lsp.<id>.java` | `""` | For a server that runs on Java (jdtls, kotlin-lsp): the JDK to run it on. **Yours only** |
| `lsp.jdtls.bundles` | `[]` | Extra jars for JDT LS. **Yours only** |

### Builds, debugging and tools

| Setting | Default | |
|---|---|---|
| `cmake.path` | `""` | The `cmake` program (empty: the one on the `PATH`). **Yours only** |
| `cmake.autoReload` | `true` | Configure again when a CMake file changes |
| `cmake.toolchain` | `""` | The compilers (empty: CMake's choice); **Build > Toolchains** lists them. **Yours only** |
| `make.path` | `""` | The `make` program. **Yours only** |
| `gradle.path`, `maven.path` | `""` | Gradle or Maven, for a build without a wrapper. **Yours only** |
| `debugger.adapter` | `""` | `"gdb"` (14 or newer), `"lldb-dap"`, `"codelldb"`, or empty for whichever is installed. **Yours only** |
| `debugger.path` | `""` | The debugger's program. **Yours only** |
| `debugger.inlineValues` | `true` | Show the paused frame's values at the ends of its lines |
| `terminal.shell` | `[]` | The Terminal window's program and its arguments (empty: `$SHELL`, or PowerShell on Windows). **Yours only** |
| `terminal.scrollback` | `10000` | Lines the terminal keeps |
| `git.path` | `""` | The `git` program. **Yours only** |
| `tools.download` | `"automatic"` | Getting language servers, debuggers, JDKs, Gradle and Maven: `"automatic"` the first time they're needed, `"ask"` first, or `"never"`. **Yours only** |

### CodeMan itself

| Setting | Default | |
|---|---|---|
| `updates.check` | `true` | Ask once a day whether there's a newer CodeMan; nothing is downloaded. **Yours only** |
| `startup.reopenLastProject` | `true` | Open the last project when CodeMan starts without one named |
| `keybindings` | `{}` | Your [shortcuts](keymap.md#changing-a-shortcut). **Yours only** |
| `extensions.<id>.enabled` | `true` | An [extension](extensions.md) turned on or off; the Extensions window sets it. **Yours only** |
| `extensions.permissions` | `{}` | What you've allowed each extension; **Tools > Extension Permissions…** changes it. **Yours only** |
