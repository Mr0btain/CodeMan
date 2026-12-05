# Phase 1: Shell and workspace

Status: **the core is in**. `codeman` opens a folder as a project and works like a small IntelliJ: a project tree,
editor tabs, shortcuts, Go to File, Find Action and Search Everywhere, with settings and sessions kept between runs.
The self-test (27 checks) passes on Linux arm64; CI runs it on Linux and tries it on Windows and macOS.

![Two editor groups and the project tree](phase1/split.png)

![Search Everywhere](phase1/search-everywhere.png)

## Running it

```bash
cmake --preset release && cmake --build --preset release
./build/release/src/app/codeman                 # the last project, or the welcome screen
./build/release/src/app/codeman ~/src/myproject  # a folder
./build/release/src/app/codeman --selftest out   # drives the app with SDL events, checks, screenshots in out/
```

Other options: `--data-dir dir` keeps settings and sessions in `dir`; `--screenshot file.png` renders one frame and
exits; `--light` starts in light mode.

## What's here

| Path | What it is |
|---|---|
| `src/app/Workbench` | The window: welcome screen, menus, commands, the keymap, opening and closing projects, sessions, file watching, the status bar, the settings and About dialogs |
| `src/app/ProjectView` | The project tree on the kit's `LazyColumn`: keyboard and mouse, context menu, new file or folder, rename, delete |
| `src/app/EditorArea` | Editor tab groups (up to two), tabs with changed dots and close buttons, open, save, reload, split |
| `src/app/QuickOpen` | The popup behind Go to File, Find Action, Search Everywhere and Recent Files |
| `src/app/ui/` | `workbench.rml` and `workbench.rcss`; every color, radius and text style comes from the kit |
| `src/core/Settings` | JSON settings with comments: defaults, then the user's file, then the project's |
| `src/core/Commands` | The command registry, and the fuzzy matcher the popups use |
| `src/core/TextFile` | Reading and writing files with their byte order mark and line ends kept |
| `src/core/FileWatcher` | Changes on disk through efsw, batched and handed to the UI thread |
| `src/project/FileTree` | The tree model (folders load when opened, excludes, refresh that keeps open folders open) and the file index |
| `src/project/Session` | Recent projects, and each project's open files, layout and open folders |
| `src/ui/Keymap` | Key chords, the default keymap, user overrides, double Shift |

## Shortcuts

Mod is Ctrl on Windows and Linux and Cmd on macOS.

| Action | Keys |
|---|---|
| Search Everywhere | Double Shift |
| Go to File | Mod+Shift+N, Mod+P |
| Find Action | Mod+Shift+A, Mod+Shift+P |
| Recent Files | Mod+E |
| Save, Save All | Mod+S, Mod+Shift+S |
| Close Tab | Mod+F4, Mod+W, middle click |
| Previous and next tab | Alt+Left, Alt+Right |
| Project tree: focus, then hide | Alt+1 |
| Select in Project | Alt+F1 |
| Back to the editor | Escape |
| Settings | Mod+Alt+S |
| In the tree | arrows, Enter, F2 or Shift+F6 to rename, Delete |

Change any of them in `settings.json`: `"keybindings": { "navigate.gotoFile": "Ctrl+T" }`, or a list of chords, or
`""` to remove a command's keys. Find Action lists every command with its keys; the ids are in
`src/app/Workbench.cpp` (`addCommands`) until Phase 2 shows them in the settings page.

## Settings and data

Settings are JSON with comments. Defaults (Help > Show Default Settings) are overridden by the user's `settings.json`
(File > Open settings.json, or the Settings dialog for colors, mode and tabs), which is overridden by a project's
`.codeman/settings.json`. Saving either file in CodeMan applies it.

CodeMan keeps its data in the user's data folder (SDL's preference path, like `~/.local/share/CodeMan/CodeMan` on
Linux): `settings.json`, `recent-projects.json`, and `projects/<name>-<hash>/session.json` for each project. Nothing
is written into a project except what you save there.

Like IntelliJ, CodeMan saves rather than asks: closing a tab, the project or the app saves changed files.

## Self-test (27 of 27 pass)

Welcome screen first; opening a project; the tree leaves out excluded folders; arrows and Enter in the tree open a
file and focus its editor; typing marks the tab changed and Ctrl+S saves; Ctrl+Shift+N, a fuzzy query and Enter open
a file; Ctrl+Shift+A finds and runs Split Right; double Shift opens Search Everywhere and Escape closes it; Alt+1
goes to the tree and then hides it; a file made outside shows in the tree and in Go to File; an open file changed
outside reloads; closing and reopening the project brings back both groups, their files, the active one, the caret
and the hidden tree; Ctrl+W saves and closes; closing a group's last tab removes the group; a settings change
switches the theme.

## Findings

1. **A `"\n"` follows Enter even when the key-down was used.** RmlUi's SDL code sends a `"\n"` text input after
   every Enter. When Enter moves focus (opening a file from the tree or from Go to File), the editor that now has
   focus received it and typed a line break into the file. The editor now acts on `"\n"` only after its own Enter
   key-down.
2. **An editor in a hidden tab has no size.** Moving its caret (a reload from disk) scrolled it sideways to "show"
   the caret in zero width. It now leaves scrolling alone until it's laid out.
3. **Ctrl+Shift+A was Select All.** The editor took Ctrl+A whatever the other modifiers were, so Find Action never
   opened while typing. Editing shortcuts now let Ctrl+Shift chords (other than Ctrl+Shift+Z) through.
4. **Kit notes** (for Tm-UI-Kit-Cpp):
   - Menus have no separators or submenus. File > Open Recent opens a second menu under the first.
   - `openMenu` needs an element to anchor to; a context menu at the mouse position would suit trees and editors.
   - The kit's `Tabs` has no close buttons or changed marks, so CodeMan draws its own tab strip. An editor-style
     tab strip may belong in the kit.
   - RmlUi's SDL code has one `resize` cursor, the diagonal one. Splitters want a left-right one (`ew-resize`).
   - There's no way to hear about the window closing before it does, so CodeMan can't ask "Save changes?" on quit
     (it saves instead, which IntelliJ does too). A close-request hook in `App` would allow either.
   - A `reproducible` window ignores all input, which is right for screenshots but means self-tests that send input
     must not use it.
   - A selector like `#id` beats a class like `.cm-hidden`, so hiding needs a rule per element. A hidden class in
     the kit's base styles, written to win, would save every app from this.

## Left for later in Phase 1's scope

- Tool-window stripes and docking, and a toolbar beyond the top bar's search and settings buttons
- Split down; the same file in both groups (needs documents shared between views, Phase 2)
- File-type icons in the tree and tabs; moving files by drag and drop
- A VS Code keymap preset
- A settings page for everything in `settings.json`, not only colors, mode and tabs
