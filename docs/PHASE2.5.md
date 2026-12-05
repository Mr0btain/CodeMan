# Phase 2.5: Workbench look and tool-window bars

Status: **the core is in**. The workbench is now rounded panels on the window background, like the Islands theme in
IntelliJ's new UI. Icon bars run down both edges for opening tool windows, and you can drag a window's button to
another bar to move it. The top bar has a project widget and a ☰ main menu, and the status bar has a breadcrumb and a
progress area. The self-test passes 46 of 46 checks on Linux, and all the unit tests pass.

![Islands, dark](phase2.5/islands.png)

![Islands, light](phase2.5/islands-light.png)

![Compact layout](phase2.5/compact.png)

## What's here

| Path | What it is |
|---|---|
| `src/app/ToolWindows` | The tool-window registry, the three panels (left, bottom, right), the two icon bars, moving windows between them, and saving the layout |
| `src/app/Tooltips` | One tooltip label for the window, shown beside whatever is hovered. The kit has no tooltips yet |
| `src/app/FileIcons.hpp` | File-type icons for the tree, the tabs and the Find window |
| `src/app/ui/icons/` | CodeMan's own icons in the kit's outline style: terminal, git branch and commit, structure, problems, run, debug, database, bookmark, and the file types |

## The layout

- **Islands.** The project tool window, each editor group, and the bottom and right tool windows are separate panels
  with `--tm-radius-panel` corners. The window background shows through 6dp gaps between them. The top bar and the
  status bar sit on the background.
- **Focus.** The panel with the keyboard focus gets an accent outline.
- **Tabs.** The tab strip is inside its editor panel, and the selected tab is a pill. It's tinted with the accent in
  the group that has focus.
- **Splitters.** The gaps are the splitters. You can't see them, but the cursor changes over them and you can drag
  them.
- **Clipping.** The panels clip their corners with RmlUi 6's clip masks. The editor draws through the render manager,
  so its text and scrollbars are clipped too.
- **Compact.** `workbench.compact` (View > Compact Layout) takes the gaps and corners away and puts hairlines between
  the parts.

## Tool windows

A tool window registers once, through `ToolWindows::add`. It gives:

- an id, a title and an icon,
- its default place, and the command that shows it (for the shortcut in its tooltip),
- a factory for its content, and a way to focus it,
- the actions in its header, and optionally views its title switches between.

Later phases and extensions add their windows the same way. A window that comes without a command gets
`view.tool.<id>` in Find Action and the View menu.

| Window | Place | Keys | Header |
|---|---|---|---|
| Project | Left | Alt+1 | Views: Project, Open Files. Select Opened File, Collapse All |
| Find | Bottom | Alt+3 | |
| Notifications | Right | | Clear All. A dot on its button marks messages you haven't seen |

- **Places.** The left bar's top group opens windows in the left panel, and its bottom group opens them in the bottom
  panel. The right bar opens them in the right panel. Each panel shows one window at a time.
- **Buttons.** Clicking a button shows or hides its window. Hover for its name and shortcut.
- **Shortcuts work as in IntelliJ.** A hidden window is shown and focused. A visible window is focused, and the
  focused one is hidden. Mod+Shift+F12 hides them all.
- **Moving.** Drag a button to another group or bar to move its window. You can also right-click the button, or use
  the ⋮ menu in the window's header: both have Move to Left, Bottom or Right, Hide, and Remove from Sidebar. View >
  Restore Tool Window Buttons brings removed buttons back.
- **Saved per project.** The session keeps where each window is and in what order, which windows are open, and the
  sizes of the panels. Find doesn't reopen, because its results aren't saved. Sessions from before this phase still
  load, using their project width and visibility.

## Top bar and status bar

- **Project widget.** The project's name with its initials in a tinted badge. Its tone comes from a hash of the name.
  Click it for the recent projects, Open Folder and Close Project.
- **Main menu.** `workbench.mainMenu` is `"button"` (one ☰ button that opens each menu), `"menuBar"`, or `"auto"`.
  `"auto"` is the default: the button on Windows and Linux and the menu bar on macOS, as in the new IntelliJ UI. View >
  Main Menu as a Menu Bar switches between them.
- **Space for later phases.** `#topbar-vcs` (the git branch, Phase 6) and `#topbar-run` (run configurations, Build,
  Run and Debug, Phase 4) are empty for now.
- **Search and Settings** have tooltips with their shortcuts.
- **Status bar.**
  - Left: a breadcrumb of the project, its folders and the file. Clicking a part reveals it in the tree.
  - Next to it: a progress area with a spinner while the project is indexed or Find in Files is searching. clangd
    and builds will report here later.
  - Right: the caret, line ending, encoding, indent, language and read-only widgets, unchanged.

## Performance

The new `codeman --bench` opens a generated 1,000,000-line C++ file in the full workbench and scrolls it. The Project
and Notifications windows are open, highlighting is on and vsync is off. On a release build on Linux arm64:

- Scrolling: 1.42 ms a frame on average, 1.92 ms at the 95th percentile. The editor's own drawing takes 0.62 ms of
  that.
- From opening the file to the first frame: 125 ms.

The spike measured 1.22 ms a frame with the editor alone. The extra 0.2 ms covers the panels, the bars and the
rounded clip masks.

## Self-test (46 of 46 pass)

Phase 2's checks pass. These checks are new, and they use real SDL mouse events:

- Project, Find and Notifications have their buttons on the right bars.
- Clicking a button opens its window, and clicking it again hides it.
- Hovering a button shows "Project   Alt+1".
- Dragging Find's button to the right bar moves the window there, and the drag doesn't count as a click. After that,
  Alt+3 opens Find on the right.
- Move to puts Notifications in the bottom panel.
- The layout survives closing and reopening the project: where the windows are, which are open, and the left panel's
  width.
- The Open Files view lists the open files.
- `workbench.compact` turns the gaps and corners off.

## Findings

1. **RmlUi doesn't lay out bare text in a flex container.** The project badge's initials didn't show until the badge
   became a block with `line-height` and `text-align`.
2. **Listeners outlive their owners at shutdown.** When `Rml::Shutdown` destroys the context, it sends `mouseout` to
   whatever is hovered. By then the `Workbench` and its timers are gone, so the tooltip listener ran on freed memory
   and the app aborted on exit. `Tooltips` and `ToolWindows` now check a liveness token before running their
   handlers.
3. **A drag ends with a click.** RmlUi sends `click` before `dragend` when the button is released over the element
   it was pressed on. The bar buttons ignore a click that follows a drag of more than 4dp. They move between bars
   after the drag event, because moving an element while its own event runs isn't safe.
4. **A lazy list that was hidden fills in a frame late.** When you switch the Project window from Open Files back to
   Project, the tree is empty for one frame.
5. **Kit notes** (for Tm-UI-Kit-Cpp):
   - Tooltips belong in the kit. CodeMan's `Tooltips` is small and could move there as-is.
   - Menus can't have submenus yet. The ☰ menu opens each top-level menu in its place, and "Move to" lists the
     places as separate items.
   - The code-tools icons and file-type icons could join the kit's icon set.
   - An icon bar (a vertical `TmNavRail` with groups, drag to reorder, and badges) is generic enough for the kit.

## Left for later in Phase 2.5's scope

- Dragging a button onto a panel, rather than onto a bar, to move its window.
- Keyboard access to the bars.
- A Files view in the Project window. Only Project and Open Files are there now.
- Detached and floating tool windows. These wait for the kit's support for several windows.
- A status-bar widget that shows the symbol at the caret. It comes with Phase 3's language support.
