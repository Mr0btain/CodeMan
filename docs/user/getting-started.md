# Getting started

CodeMan is an IDE for C, C++, Java and Kotlin, in the spirit of IntelliJ IDEA and CLion. Other languages come in as
[extensions](extensions.md).

## Install it

Every release on the [releases page](https://github.com/Mr0btain/CodeMan/releases) comes in two sizes:

- **`codeman-<version>-<platform>`**, the small one: CodeMan downloads a language server, debugger, JDK, Gradle or
  Maven the first time a project needs one.
- **`codeman-full-<version>-<platform>`**, the full one: those tools come inside, for machines that can't reach the
  internet. It's much bigger.

Both work the same. A tool already on your system (clangd, gdb, a JDK on the `PATH`) is used before either.

**Linux** (x86_64 and arm64; glibc 2.35 or newer: Ubuntu 22.04, Debian 12, Fedora 36 and later):

- The **AppImage** runs as it is: `chmod +x codeman-*.AppImage`, then run it.
- The **`.tar.gz`** unpacks to `bin/codeman` and the files around it. To get it in your applications menu,
  unpack it into `~/.local`:

  ```bash
  tar -xzf codeman-0.1.0-linux-x86_64.tar.gz --strip-components=1 -C ~/.local
  ```

**macOS** (one app for Apple silicon and Intel; the full package comes in one of each): open the `.dmg` and drag
CodeMan to Applications. If macOS says it can't check the app for malicious software, that build wasn't notarized:
Control-click the app, choose **Open**, and confirm.

**Windows** (x64 and arm64): run the `.msi`, which adds CodeMan to the Start menu. A newer `.msi` replaces the one
installed. Or unpack the `.zip` anywhere and run `codeman.exe`.

## The first start

CodeMan opens on its welcome screen: **New Project…**, **Open Folder…**, and the projects you've opened before.
After that, it opens the last project you had, with the files you had open (`startup.reopenLastProject` in
[settings](settings.md) turns that off). `codeman <folder>` opens a folder from a terminal.

**New Project** makes one that builds, runs and has a test: C++ with CMake, Java with Gradle or Maven, or Kotlin
with Gradle. Pick the language, a name and a folder, and for Java and Kotlin a package and a JDK.

**Open Folder** opens any folder as a project. CodeMan recognises a CMake project (`CMakeLists.txt`), a Makefile, and
a Gradle or Maven build, and makes run configurations from what it finds.

### Trusting a project

A project's build files can run any command: `CMakeLists.txt`, a `Makefile`, `build.gradle`, `pom.xml`. So when you
open a folder, CodeMan doesn't configure, load or build it until you say you trust it. Until then you can read, edit
and search it. The CMake window says what's waiting, with **Trust and Configure** (or **Trust and Load** for a
Makefile); **File > Trust Project** does the same. CodeMan remembers projects you trust, and ones you made with New
Project start out trusted.

Trust a project only if you trust where it came from. Settings in a project's own `.codeman/settings.json` can't
choose which programs CodeMan runs, what it downloads, or your shortcuts: only [your own settings](settings.md) can.

## Finding your way around

- **Search Everywhere**: press **Shift twice**. Files, classes, symbols and commands, all at once.
- **Tabs**: drag a tab along the strip to put it somewhere else. A middle click closes it.
- **Find Action** (`Ctrl+Shift+A`, macOS `Shift+Cmd+A`) runs any command by its name.
- **Go to File** (`Ctrl+Shift+N` or `Ctrl+P`), **Go to Class** (`Ctrl+N`), **Recent Files** (`Ctrl+E`).
- **Tool windows** sit along the window's edges: Project (`Alt+1`), Find, Run, Debug, Problems, Structure, Git,
  Terminal and others. Click a button on an edge, or use its shortcut, to show or hide one. Drag a button to another
  edge to move its window there.
- The **☰** button (the menu bar on macOS) holds every menu.

The [keyboard shortcuts](keymap.md) page lists every shortcut, and how to change them. They're IntelliJ's, so
IntelliJ's habits carry over.

## Languages and tools

| Language | Smarts from | Builds |
|---|---|---|
| C and C++ | clangd | CMake (with its presets) and Makefiles |
| Java | Eclipse JDT Language Server | Gradle and Maven |
| Kotlin | kotlin-lsp | Gradle |
| CMake | highlighting and folding | |

The language servers give errors as you type (in the editor and the **Problems** window), completion, Go to
Declaration (`Ctrl+B`), Find Usages (`Alt+F7`), Rename (`Shift+F6`), quick fixes (`Alt+Enter`), Reformat
(`Ctrl+Alt+L`), hierarchies, and documentation (`Ctrl+Q`, macOS `F1`).

When one isn't on your system, the small package downloads it the first time a project needs it, with its progress in
the status bar. `tools.download` in your settings can make CodeMan ask first, or never download. A tool in your
settings (`lsp.clangd.path`, say) or on the `PATH` comes first.

For Java and Kotlin, each project picks its JDK (**File > Project JDK…**), which can download one: Temurin, Zulu,
Corretto and others. A build without a Gradle or Maven wrapper uses the one on your `PATH`, or downloads one.

## Building, running and debugging

- **Build** (`Ctrl+F9`) builds the chosen target; compiler errors in the **Build** window go to their line when
  clicked. A CMake project's profiles come from its `CMakePresets.json`; without one, there's a Debug profile.
- **Run** (`Shift+F10`) runs the chosen run configuration, with its output in the **Run** window. **Run > Edit
  Configurations…** changes its arguments, working folder and environment.
- **Debug** (`Shift+F9`) runs it under the debugger: gdb 14 or newer, lldb-dap or CodeLLDB for C and C++ (CodeMan
  downloads CodeLLDB when there's none), and java-debug for Java and Kotlin. Click in the gutter, or press
  `Ctrl+F8`, for a breakpoint. Step with `F8`, `F7` and `Shift+F8`; `F9` resumes.
- **Tests**: CTest, JUnit through Gradle or Maven. **Run > Run All Tests** shows them in the **Tests** window.
- **Gradle and Maven**: in a project built with Gradle or Maven (and not CMake), the top bar's run widget lists the
  build's tasks (or phases) and the project's main classes. ▶ runs the one shown, which is the last one you ran:
  a task from the widget or from the **Gradle** window (double-click it, or press Enter). Until you run one, it's
  the `run` task of Gradle's application plugin, if the build has one.

## Git

When the project is in a git repository: changes show in the gutter, the **Commit** window (`Alt+0`) commits
(`Ctrl+K`), and Push (`Ctrl+Shift+K`), Pull (`Ctrl+T`) and branches (`` Ctrl+Shift+` ``) are in the **Git** menu. CodeMan
uses the `git` on your `PATH`. Before it runs a repository's own hooks or helpers, it asks.

## Where CodeMan keeps things

Your settings and CodeMan's own files are in its data folder:

| | |
|---|---|
| Linux | `~/.local/share/CodeMan/CodeMan/` (or under `$XDG_DATA_HOME`) |
| macOS | `~/Library/Application Support/CodeMan/CodeMan/` |
| Windows | `%APPDATA%\CodeMan\CodeMan\` |

In it: `settings.json` ([settings](settings.md)), `extensions/` (installed [extensions](extensions.md)),
`servers/`, `jdks/` and `gradle/` (downloaded tools), `projects/` (each project's open files and layout),
`recent-projects.json`, and `crashes/`. `codeman --data-dir <folder>` uses another folder, for a portable copy.

A project's own settings go in `.codeman/settings.json` in the project.

## Updates

Once a day CodeMan asks GitHub whether there's a newer release, and if there is, says so once, with a button that
opens its page. It never downloads or installs anything itself. **Help > Check for Updates…** asks at any time;
`"updates": { "check": false }` in your settings stops the daily check.

## If CodeMan crashes

It writes what happened to a file in `crashes/` in the data folder. The next time it starts, it tells you and lets
you choose: **Report on GitHub** opens a new GitHub issue in your browser, filled in with the report (your home
folder written as `~`), for you to read and submit, or not; **Open Report** shows the file; **Don't Send** does
nothing. Nothing is sent anywhere unless you submit the issue yourself.

## Uninstalling

Delete the AppImage, the folder you unpacked, the app in Applications, or uninstall CodeMan from Windows' Settings.
Your settings and downloaded tools stay in the data folder until you delete it as well.
