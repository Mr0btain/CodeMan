# Phase 2: Editor core

Status: **the core is in**. The editor now runs on a persistent piece tree, with an editing model that knows nothing
about the UI. It has multiple carets, grouped undo, IntelliJ's editing commands, soft wrap, encodings and line endings,
find and replace with PCRE2, Find in Files with a results window, autosave, and a large-file mode. 59 unit test cases
pass, and the app's self-test passes 35 of 35 checks on Linux.

![The find bar](phase2/find.png)

![Find in Files](phase2/find-in-files.png)

## What's here

| Path | What it is |
|---|---|
| `src/core/TextBuffer` | A persistent treap piece tree. Edits split and merge it; a snapshot is an O(1) copy of the root that other threads can read while editing goes on |
| `src/editor/EditModel` | Selections, typing, undo and redo, and every editing command, with no UI. Undo groups typing and deleting within 1.5 s; moving the caret starts a new group |
| `src/ui/TextLayout` | Columns with tabs and wide characters, soft-wrap line breaking, and a Fenwick tree that maps lines to wrapped rows |
| `src/ui/EditorElement` | The RmlUi element over the model: drawing, mouse selection, scrollbars with match markers, indent guides, bracket matching |
| `src/core/TextFile` | Encodings: UTF-8, UTF-16 LE and BE, Windows-1252 and Latin-1, found from the byte order mark or the bytes themselves |
| `src/core/Search` | PCRE2 (JIT, UTF, Unicode properties) for plain, whole-word and regex search, and `$1` / `${name}` replacements |
| `src/project/FindInFiles` | A walker thread and up to 8 search threads. It honours `.gitignore`, excludes and file masks, and searches open editors' unsaved text |
| `src/project/GitIgnore` | `.gitignore` rules, with memoized matching so a hostile pattern can't take exponential time |
| `src/app/FindBar` | The find and replace bar over each editor group |
| `src/app/FindInFilesView` | The Find in Files popup and the Find tool window |
| `src/app/Timers` | Delayed tasks on the UI thread, for debouncing and autosave (the kit has no timers yet) |

## Shortcuts added

Mod is Ctrl on Windows and Linux and Cmd on macOS. Where macOS differs, its keys come second.

| Action | Keys |
|---|---|
| Find, Replace | Mod+F, Mod+R |
| Next and previous match | F3, Shift+F3 (Mod+G, Mod+Shift+G) |
| In the find bar | Enter, Shift+Enter, Alt+Enter selects every match, Escape |
| Find in Files, Replace in Files | Mod+Shift+F, Mod+Shift+R; Ctrl+Enter moves the results to the Find window |
| Find window | Alt+3 |
| Go to Line:Column | Mod+G (Mod+L) |
| Duplicate line or selection | Mod+D |
| Delete line | Mod+Y (Mod+Backspace) |
| Move line up or down | Alt+Shift+Up, Alt+Shift+Down |
| Join lines | Mod+Shift+J (Ctrl+Shift+J) |
| Line comment, block comment | Mod+/, Mod+Shift+/ (Mod+Alt+/) |
| Toggle case | Mod+Shift+U |
| Extend and shrink selection | Mod+W, Mod+Shift+W (Alt+Up, Alt+Down) |
| Next occurrence, unselect, all | Alt+J, Alt+Shift+J, Mod+Alt+Shift+J (Ctrl+G, Ctrl+Shift+G, Ctrl+Mod+G) |
| Add caret above or below | Mod+Alt+Up, Mod+Alt+Down; Alt+Shift+click; Alt+drag for a column |
| New line above | Mod+Alt+Enter; Shift+Enter starts a line below |
| Matching bracket | Mod+Shift+M (Ctrl+M) |
| Redo | Mod+Shift+Z |
| Close tab | Mod+F4 (Mod+W) |

Ctrl+W is Extend Selection now, as in IntelliJ, so closing a tab moved to Ctrl+F4 on Windows and Linux. `edit.*`
commands run in the focused editor before its own keys. Text fields keep theirs, so Ctrl+D in the find field doesn't
duplicate a line.

## Files

- **Changed state** comes from the undo state, so undoing back to the saved text clears the dot.
- **Encodings:** click the encoding in the status bar to reopen the file as another one, or convert it and save.
  Characters the target encoding can't hold stop the save, and the message says why.
- **Line endings:** click LF or CRLF in the status bar, or use Code > Line Endings. The change is one undoable edit.
- **Changes on disk:** a file you haven't edited reloads as an undoable edit. If you have edited it, a dialog asks
  whether to load from disk (undo brings your text back) or keep yours.
- **Autosave** (`files.autoSave`): `afterDelayAndFocusLoss` (the default), `afterDelay`, `onFocusLoss` or `off`.
  The delay is `files.autoSaveDelay` seconds (15).
- **Large files:** past `files.largeFileMB` (20), highlighting and soft wrap are off. Past `files.readOnlyMB` (200),
  the file opens read-only; File > Read-Only toggles it.
- **Soft wrap:** View > Soft-Wrap for one file, `editor.softWrap` for all of them, and `editor.softWrapFiles`
  (like `["*.md", "*.txt"]`) for some.

## Performance

These figures come from the release spike on a generated 1,000,000-line C++ file, on Linux arm64:

- Scrolling: 1.22 ms a frame, on average.
- From a keystroke to its frame: 1.21 ms.
- From opening the file to the first frame: 68 ms.

## Self-test (35 of 35 pass)

Phase 1's checks pass, with Ctrl+W changed to Ctrl+F4. These checks are new:

- Ctrl+D duplicates a line and Ctrl+Z undoes it.
- Ctrl+F opens the find bar, it counts matches, and Escape closes it.
- Find in Files finds matches, and the results move to the Find window.
- Alt+3 hides the Find window.

## Findings

1. **Ctrl+Y and Ctrl+W change meaning.** In IntelliJ they're Delete Line and Extend Selection, not Redo and Close.
   We kept IntelliJ's keys. Redo is Ctrl+Shift+Z and Close is Ctrl+F4, and macOS keeps Cmd+W.
2. **Windows-1252 has five unmapped bytes** (0x81, 0x8D, 0x8F, 0x90, 0x9D). They now decode to the matching C1
   control characters and encode back to themselves, so any file survives a round trip.
3. **Glob matching could backtrack exponentially** on a hostile `.gitignore` in a cloned repository. It's memoized
   now, and very long patterns and paths are refused.
4. **Kit notes** (for Tm-UI-Kit-Cpp):
   - The kit has no timers. CodeMan has a small thread that posts to the UI thread; `App::after(ms, task)` would be
     better.
   - Focus loss is checked each frame with `SDL_GetWindowFlags`. A window focus event in `App` would replace this.
   - `TextField` has no way to select its text. CodeMan reaches into the RmlUi input to select the find query.
   - Dialogs take buttons but nothing else. The conflict dialog would like a "don't ask again" check box.

## Left for later in Phase 2's scope

- Folding and the sticky scope header need tree-sitter structure, so they come with Phase 3's language packs.
- Undo doesn't yet survive closing a file.
- Replace in Files writes closed files without a preview of each change.
- The same file in both editor groups, sharing one model.
- A settings page for the new editor and file settings. For now they're in `settings.json`.
