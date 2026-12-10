# Keyboard shortcuts

CodeMan's shortcuts are IntelliJ IDEA's and CLion's, so if you know those, you know these. On macOS, Cmd
takes Ctrl's place in most of them, as in IntelliJ's macOS keymap.

You don't need to remember them:

- **Find Action** (`Ctrl+Shift+A`, macOS `Shift+Cmd+A`; `Ctrl+Shift+P` works too) runs any command by name and
  shows its shortcut.
- **Search Everywhere**: press **Shift twice**. It finds files, classes, symbols and commands at once.
- The menus show each command's shortcut beside it.

## Changing a shortcut

The quick way is **File > Settings… > Keymap**. Search for a command (by name, or by the keys it's on), click it, and
press its new keys. **Backspace** takes its shortcut away, and **Reset** puts the default back. A shortcut that
another command also has says so in orange. Escape closes the window, so it can't be recorded there; give a
command Escape in `settings.json` instead.

The keymap page writes the same thing you can write by hand. Shortcuts are in your `settings.json` (**File > Open settings.json**), under `"keybindings"`, by the command's id
(the last column below):

```jsonc
"keybindings": {
    "edit.duplicate": "Ctrl+Shift+D",                      // replaces Ctrl+D
    "navigate.gotoFile": ["Ctrl+P", "Ctrl+Alt+O"],          // more than one
    "vcs.pull": ""                                          // none: Ctrl+T does nothing now
}
```

A command you name loses its default shortcuts and gets yours. A chord is modifiers and a key joined by `+`:

- The modifiers are `Ctrl`, `Alt` (or `Option`), `Shift`, `Cmd` (or `Meta`, `Super`), and `Mod`, which is Cmd on
  macOS and Ctrl elsewhere. Use `Mod` in a settings file you share between machines.
- The key is a letter, a digit, `F1` to `F12`, `Enter`, `Escape`, `Tab`, `Space`, `Backspace`, `Delete`,
  `Insert`, `Home`, `End`, `PageUp`, `PageDown`, `Left`, `Right`, `Up`, `Down`, or one of `` , . / ; [ ] - = ` ' \ ``.

The change takes effect when you save the file. A project's `.codeman/settings.json` can't change shortcuts:
only your own settings can.

## The defaults

The table lists each command where its menu has it. "—" means the command has no shortcut on that platform;
it's still in its menu and in Find Action. On Windows and Linux, CodeMan follows IntelliJ in leaving Quit without
a key (Ctrl+Q is Quick Documentation there) and using Ctrl+W for Extend Selection, not Close Tab.

### File

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Save | `Ctrl+S` | `Cmd+S` | `file.save` |
| Save All | `Ctrl+Shift+S` | `Shift+Cmd+S` | `file.saveAll` |
| Close Tab | `Ctrl+F4` | `Cmd+F4`, `Cmd+W` | `editor.close` |
| Settings | `Ctrl+Alt+S` | `Alt+Cmd+S` | `app.settings` |
| Exit | — | `Cmd+Q` | `app.quit` |

### Edit

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Undo | `Ctrl+Z` | `Cmd+Z` | `edit.undo` |
| Redo | `Ctrl+Shift+Z` | `Shift+Cmd+Z` | `edit.redo` |
| Cut | `Ctrl+X` | `Cmd+X` | `edit.cut` |
| Copy | `Ctrl+C` | `Cmd+C` | `edit.copy` |
| Paste | `Ctrl+V` | `Cmd+V` | `edit.paste` |
| Select All | `Ctrl+A` | `Cmd+A` | `edit.selectAll` |
| Duplicate Line or Selection | `Ctrl+D` | `Cmd+D` | `edit.duplicate` |
| Delete Line | `Ctrl+Y` | `Cmd+Backspace` | `edit.deleteLine` |
| Join Lines | `Ctrl+Shift+J` | `Ctrl+Shift+J` | `edit.joinLines` |
| Toggle Case | `Ctrl+Shift+U` | `Shift+Cmd+U` | `edit.toggleCase` |
| Find | `Ctrl+F` | `Cmd+F` | `find.find` |
| Replace | `Ctrl+R` | `Cmd+R` | `find.replace` |
| Find Next | `F3` | `Cmd+G` | `find.next` |
| Find Previous | `Shift+F3` | `Shift+Cmd+G` | `find.previous` |
| Find in Files | `Ctrl+Shift+F` | `Shift+Cmd+F` | `find.inFiles` |
| Replace in Files | `Ctrl+Shift+R` | `Shift+Cmd+R` | `find.replaceInFiles` |

### Selection

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Move Line Up | `Alt+Shift+Up` | `Alt+Shift+Up` | `edit.moveLineUp` |
| Move Line Down | `Alt+Shift+Down` | `Alt+Shift+Down` | `edit.moveLineDown` |
| Extend Selection | `Ctrl+W` | `Alt+Up` | `edit.extendSelection` |
| Shrink Selection | `Ctrl+Shift+W` | `Alt+Down` | `edit.shrinkSelection` |
| Add Selection for Next Occurrence | `Alt+J` | `Ctrl+G` | `edit.selectNextOccurrence` |
| Unselect Occurrence | `Alt+Shift+J` | `Ctrl+Shift+G` | `edit.unselectOccurrence` |
| Select All Occurrences | `Ctrl+Alt+Shift+J` | `Ctrl+Cmd+G` | `edit.selectAllOccurrences` |
| Add Caret Above | `Ctrl+Alt+Up` | `Alt+Cmd+Up` | `edit.addCaretAbove` |
| Add Caret Below | `Ctrl+Alt+Down` | `Alt+Cmd+Down` | `edit.addCaretBelow` |

### View

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Project window | `Alt+1` | `Alt+1` | `view.toggleProject` |
| Find window | `Alt+3` | `Alt+3` | `view.toggleFind` |
| Structure window | `Alt+7` | `Alt+7` | `view.toggleStructure` |
| Problems window | `Alt+6` | `Alt+6` | `view.toggleProblems` |
| Terminal window | `Alt+F12` | `Alt+F12` | `view.toggleTerminal` |
| Commit window | `Alt+0` | `Alt+0` | `view.toggleCommit` |
| Git window | `Alt+9` | `Alt+9` | `view.toggleGit` |
| Hide All Tool Windows | `Ctrl+Shift+F12` | `Shift+Cmd+F12` | `view.hideToolWindows` |

### Navigate

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Move Caret to Matching Brace | `Ctrl+Shift+M` | `Ctrl+M` | `edit.matchingBracket` |
| Go to File | `Ctrl+Shift+N`, `Ctrl+P` | `Shift+Cmd+N`, `Cmd+P` | `navigate.gotoFile` |
| Find Action | `Ctrl+Shift+A`, `Ctrl+Shift+P` | `Shift+Cmd+A`, `Shift+Cmd+P` | `navigate.findAction` |
| Recent Files | `Ctrl+E` | `Cmd+E` | `navigate.recentFiles` |
| Recent Locations | `Ctrl+Shift+E` | `Shift+Cmd+E` | `navigate.recentLocations` |
| Go to Class | `Ctrl+N` | `Cmd+N` | `navigate.gotoClass` |
| Go to Symbol | `Ctrl+Alt+Shift+N` | `Alt+Shift+Cmd+N` | `navigate.gotoSymbol` |
| Go to Line:Column | `Ctrl+G` | `Cmd+L` | `navigate.gotoLine` |
| Previous Tab | `Alt+Left` | `Alt+Left` | `editor.previousTab` |
| Next Tab | `Alt+Right` | `Alt+Right` | `editor.nextTab` |
| Select in Project | `Alt+F1` | `Alt+F1` | `project.reveal` |
| Go to Declaration | `Ctrl+B` | `Cmd+B` | `navigate.declaration` |
| Find Usages | `Alt+F7` | `Alt+F7` | `navigate.findUsages` |
| Call Hierarchy | `Ctrl+Alt+H` | `Ctrl+Alt+H` | `navigate.callHierarchy` |
| Type Hierarchy | `Ctrl+H` | `Ctrl+H` | `navigate.typeHierarchy` |
| Switch Header/Source | `Ctrl+Alt+Home` | `Ctrl+Cmd+Up` | `navigate.switchHeaderSource` |
| Back | `Ctrl+Alt+Left` | `Cmd+[` | `navigate.back` |
| Forward | `Ctrl+Alt+Right` | `Cmd+]` | `navigate.forward` |

### Code

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Comment with Line Comment | `Ctrl+/` | `Cmd+/` | `edit.commentLine` |
| Comment with Block Comment | `Ctrl+Shift+/` | `Alt+Cmd+/` | `edit.commentBlock` |
| Start New Line Before Current | `Ctrl+Alt+Enter` | `Alt+Cmd+Enter` | `edit.newLineAbove` |
| Basic Completion | `Ctrl+Space` | `Ctrl+Space` | `code.completion` |
| Rename | `Shift+F6` | `Shift+F6` | `refactor.rename` |
| Reformat Code | `Ctrl+Alt+L` | `Alt+Cmd+L` | `code.reformat` |
| Auto-Indent Lines | `Ctrl+Alt+I` | `Ctrl+Alt+I` | `code.autoIndent` |
| Show Context Actions | `Alt+Enter` | `Alt+Enter` | `code.showActions` |
| Parameter Info | `Ctrl+Shift+Space` | `Ctrl+Shift+Space` | `code.parameterInfo` |
| Collapse | `Ctrl+-` | `Cmd+-` | `editor.collapse` |
| Expand | `Ctrl+=` | `Cmd+=` | `editor.expand` |
| Collapse All | `Ctrl+Shift+-` | `Shift+Cmd+-` | `editor.collapseAll` |
| Expand All | `Ctrl+Shift+=` | `Shift+Cmd+=` | `editor.expandAll` |

### Build

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Build | `Ctrl+F9` | `Cmd+F9` | `build.build` |

### Run and debug

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Stop | `Ctrl+F2` | `Cmd+F2` | `run.stop` |
| Run | `Shift+F10` | `Shift+F10` | `run.run` |
| Run window | `Alt+4` | `Alt+4` | `view.toggleRun` |
| Debug window | `Alt+5` | `Alt+5` | `view.toggleDebug` |
| Debug | `Shift+F9` | `Shift+F9` | `debug.debug` |
| Resume Program | `F9` | `F9` | `debug.resume` |
| Step Over | `F8` | `F8` | `debug.stepOver` |
| Step Into | `F7` | `F7` | `debug.stepInto` |
| Step Out | `Shift+F8` | `Shift+F8` | `debug.stepOut` |
| Toggle Line Breakpoint | `Ctrl+F8` | `Cmd+F8` | `debug.toggleBreakpoint` |
| Edit Breakpoint | `Ctrl+Shift+F8` | `Shift+Cmd+F8` | `debug.editBreakpoint` |
| Evaluate Expression | `Alt+F8` | `Alt+F8` | `debug.evaluate` |
| Run to Cursor | `Alt+F9` | `Alt+F9` | `debug.runToCursor` |
| Attach to Process | `Ctrl+Alt+F5` | `Alt+Cmd+F5` | `debug.attach` |

### Git

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Commit | `Ctrl+K` | `Cmd+K` | `vcs.commit` |
| Push | `Ctrl+Shift+K` | `Shift+Cmd+K` | `vcs.push` |
| Pull | `Ctrl+T` | `Cmd+T` | `vcs.pull` |
| Branches | `` Ctrl+Shift+` `` | `` Shift+Cmd+` `` | `vcs.branches` |

### Help

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Quick Documentation | `Ctrl+Q` | `F1` | `help.quickDocumentation` |

### In the editor

| Command | Windows and Linux | macOS | Id |
|---|---|---|---|
| Indent | `Tab` | `Tab` | `edit.indent` |
| Unindent | `Shift+Tab` | `Shift+Tab` | `edit.unindent` |
| Focus Editor | `Escape` | `Escape` | `view.focusEditor` |
