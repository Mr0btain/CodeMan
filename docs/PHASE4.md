# Phase 4: CMake projects, build and run

Status: **in progress**. Parts 1 to 3 are done.

- **Part 1: the project model.** Profiles from CMake presets, configuring in the background, targets from CMake's
  File API, and clangd pointed at the build's `compile_commands.json`.
- **Part 2: building.** Build, Rebuild and Clean, for one target or all, from the top bar and the Build menu. Output
  goes to a Build window, where GCC, Clang, MSVC and linker errors are clickable.
- **Part 3: running.** Run configurations (target, arguments, working folder, environment), Run from the top bar,
  and a Run window with the program's output and a line for its input.

## The project model (part 1)

- **Which projects.** A folder with a `CMakeLists.txt` at its root is a CMake project. Other folders are unchanged.
- **Trust first.** Configuring runs the project's own CMake code, and that can run any command. So nothing runs
  until you trust the project.
  - When a CMake project opens for the first time, a message says so. The CMake window shows a banner with
    **Trust and Configure**.
  - Reload CMake Project counts as trusting it.
  - Trust is kept in the project's session, in CodeMan's data folder. A project can't mark itself trusted.
- **Profiles.**
  - The configure presets of `CMakePresets.json` and `CMakeUserPresets.json` become profiles, in file order.
    Hidden presets are left out, and so are presets whose `condition` doesn't hold on this system.
  - Inheritance works across both files, with one or more parents. A field comes from the preset or its nearest
    parent that sets it.
  - In `binaryDir`, these macros are expanded: `${sourceDir}`, `${sourceParentDir}`, `${sourceDirName}`,
    `${presetName}`, `${generator}`, `${hostSystemName}`, `${fileDir}`, `${pathListSep}`, `${dollar}`, `$env{}` and
    `$penv{}`. A relative folder is relative to the source folder.
  - Conditions: `const`, `equals`, `notEquals`, `inList`, `notInList`, `matches`, `notMatches`, `anyOf`, `allOf` and
    `not`.
  - What's wrong with the preset files (bad JSON, a missing parent, no `binaryDir`) is reported as a message.
  - Without presets, there's one profile, **Debug**, in `cmake-build-debug`, as CLion makes.
  - The CMake window's title switches profiles. The one chosen is kept in the session.
- **Configuring.**
  - The program is `cmake.path` from your settings, or `cmake` on PATH. A project's settings can't change it.
  - With a preset: `cmake -S <root> --preset <name> -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`.
  - Without: `cmake -S <root> -B <dir> -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`, with `-G Ninja`
    when Ninja is installed and the folder has no cache yet. A build folder keeps the generator it was made with.
  - It runs in the background when a trusted project opens, when the profile changes, and on Reload CMake Project.
    Stop CMake ends it.
  - Its output streams into the new **CMake** tool window, at the bottom. CMake's errors and warnings are colored,
    with the indented lines that belong to them.
  - The status bar says "Configuring CMake…" meanwhile.
- **The model.** Before each configure, CodeMan writes a File API query in the build folder. It asks for the code
  model and the CMake files. From the reply it reads:
  - the generator and CMake's version;
  - the configuration (the profile's build type, or the first one of a multi-config generator);
  - each target's name, type, outputs, source folder and sources (generated ones left out);
  - the project's own CMake files, without CMake's modules or generated files.

  A failed configure keeps the last good model. Opening a project reads the last reply at once, before configuring
  again, so targets and `compile_commands.json` are there from the start.
- **clangd.** A server in a pack can name a `compileCommandsArgument`; the cpp pack's is
  `--compile-commands-dir={dir}`. When a configure brings a `compile_commands.json`, servers that take one restart
  with it. Servers that start later get it as they start. Your `lsp.<id>.args` still come after it.
- **Reconfiguring on change.** When the file watcher reports a change in a folder that holds one of the project's
  CMake files (or its presets), and the file's time has changed, CodeMan configures again. `cmake.autoReload`
  turns this off.
- **A Build menu.** It has Reload CMake Project and Stop CMake. Building and running join it in later parts.

## Building (part 2)

- **The build target.** The top bar's run slot shows it, with a menu: **All Targets**, then the project's targets,
  executables first (interface libraries are left out). The choice is kept in the session. Next to it is **Build**
  (the hammer), which turns into **Stop** while a build runs.
- **Commands,** in the Build menu and Find Action:
  - **Build** (Ctrl+F9): the chosen target. **Build Project**: all of them.
  - **Rebuild**: the chosen target, cleaning first (`--clean-first`). **Clean**: the `clean` target.
  - **Stop Build**. **Select Build Target…**, and **Build** in the View menu for the window. (Part 3 moved Ctrl+F2
    to **Stop**, which stops a run or a build.)
- **What runs.** `cmake --build <build folder> [--config <configuration>] [--target <target>] [--clean-first]`,
  in the build folder. `--config` is passed only for multi-config generators (Visual Studio, Xcode, Ninja
  Multi-Config). The program is the same `cmake` as configuring uses.
- **Before building:** open files are saved. A build waits for a configure that's running, and a project whose last
  configure failed is configured again first. A project that isn't trusted doesn't build, since building runs its
  code too; CodeMan says so and shows the CMake window.
- **Stopping.** Builds (and configures) now start in a process group of their own (a job object on Windows), so
  Stop ends the compilers and tools under `cmake --build` too. Before, a killed `cmake` left its children holding
  the output open.
- **The Build window,** at the bottom, opens when a build starts. Its output streams a line at a time, and keeps the
  last 20,000 lines. It follows the end unless you've scrolled up.
  - Problems are read from each line (`src/project/BuildOutput.cpp`):
    - GCC and Clang: `file:line:column: error: …`, also without a column, with `warning`, `note` and
      `fatal error`.
    - MSVC: `file(line,column): error C2065: …`, with MSBuild's `12>` prefix.
    - Linkers: `ld`, `lld`, `collect2`, `undefined reference` lines, and MSVC's `LNK` errors.
    - Relative paths are relative to the build folder, or to the folder in make's last "Entering directory".
    - Terminal color codes are removed first.
  - Errors are red, warnings yellow, notes muted. One that names a file is underlined on hover, and a click opens the
    file at its line and column (with Back to return).
  - The last line sums up: "Build demo finished in 2.1 s: 0 errors, 1 warning.", in green, or the failure in red.
- **The status bar** shows "Build demo…" while it runs, and the result after. When the Build window is hidden, its
  button gets a dot; a failed build shows the window.

## Running (part 3)

- **Run configurations** (`src/project/RunConfigs.cpp`). Each has a name, a CMake executable target, program
  arguments, a working folder, environment variables, and "Build before running" (on by default).
  - CodeMan makes one for each executable target, named after it, as CLion does. They follow the targets: a new
    executable gets one, and one whose target goes is dropped.
  - Editing one makes it yours: it stays when its target goes, and keeps what you set.
  - They're kept in the project's session, in CodeMan's data folder, with the one chosen. A project's files can't
    add them, so opening a project never sets up something to run.
  - Arguments are split as a POSIX shell would: spaces separate, quotes group, a backslash escapes. Nothing is
    expanded.
  - The working folder is the executable's when empty; a relative one is relative to the project.
  - Environment variables are `NAME=value`, one per line or separated by `;`, set over CodeMan's own.
- **The top bar.** The widget from part 2 now chooses a run configuration: its menu lists them, then **All Targets**
  and the targets that only build, then the CMake profiles when there's more than one, then **Edit
  Configurations…**. It reads "demo", or "demo | Release" with several profiles. Choosing a configuration makes Build
  build its target. A new project chooses its first executable.
- **Run** (Shift+F10, the ▷ button, and the new Run menu): saves the files, builds the target if the configuration
  says to, and runs its executable. A failed build doesn't run, and says so. Running a project that isn't trusted is
  refused, as building is. Run again stops the program and starts over.
- **Stop** (Ctrl+F2, the ■ button): stops the program, or the build it waits for. The program runs in a process group
  of its own, as builds do, so what it started stops too.
- **The Run window** (Alt+4), at the bottom:
  - The command, then the program's output (stdout and stderr together) as it comes.
  - A line that starts with a place, like `src/main.cpp:12: check failed` or `t.cpp(40): ...` (assertions, GoogleTest,
    doctest), is clickable when the file exists. It's red when it says it failed, an error or an assertion.
  - A field under the output sends a typed line to the program's input; it's shown in the output in the accent color.
    It's turned off when nothing runs.
  - "Process finished with exit code 3" at the end, in red when it isn't 0. The status bar says it too.
  - Rerun and Stop are in its header.
- **Edit Configurations…** (Run menu, or the widget's menu): a dialog with the configuration to edit, its name,
  target, arguments, working directory, environment and "Build before running". **Duplicate** copies one,
  **Remove** deletes one (one is always left), and names must be unique.
- **Processes** can now be given environment variables (`ProcessOptions`), on POSIX and Windows.

## Self-test (115 of 115 pass)

The Phase 3 checks pass. These are new, and run when cmake is installed:

- A CMake project isn't configured until it's trusted. Nothing is written in the project before then.
- Reload CMake Project configures it, and the `demo` target comes from the File API, with its source.
- The output is in the CMake window, ending with "Found 1 target".
- Language servers are pointed at the build's `compile_commands.json`.
- clangd starts with `--compile-commands-dir` for the build folder (when clangd is installed).
- Changing `CMakeLists.txt` on disk reconfigures it through the file watcher, and the new target shows.
- A CMake error fails the configure, the error is in the output, and the last model stays.
- The session keeps the trust and the profile.

Part 2's:

- A build started while CMake configures waits for it, and the Build window opens.
- Once CMake is done, the build runs and the executable is there; the output ends with "finished".
- A compile error fails the build, with the error's file and line, and clicking it in the Build window opens the
  file at that line.
- Clean removes what was built; Rebuild builds it again, with `--clean-first`.
- Stop Build ends a build of a target that sleeps for 30 seconds, at once.
- The session keeps the build target.

Part 3's:

- The top bar shows the run configuration made for the `demo` executable, with Run.
- Run builds the target, then runs it with its arguments (one with a space), an environment variable and a relative
  working folder.
- `main.cpp:2: check failed` in its output is a problem with that file and line.
- A line sent to its input reaches it, and the exit code (3) shows.
- Stop ends a program waiting for input.
- A compile error stops Run before it runs, and the Build window shows.
- Edit Configurations saves a changed argument, and the configuration becomes the user's.
- The session keeps the configurations and the one chosen.

The unit tests cover presets (inheritance across both files, macros, `$env{}`, conditions, broken files, this
repository's own presets) and reading a File API reply. Part 2 adds the build output parser (GCC, Clang, MSVC,
linkers, make's folders, color codes), the build command, and stopping a process tree. Part 3 adds splitting
arguments, environment variables, keeping configurations in step with the targets, the working folder, places in a
program's output, and passing an environment to a process.

## Performance

After part 2: 0.89 ms per scroll frame and 136 ms to the first frame on the 1,000,000-line benchmark (part 1
measured 1.39 ms and 155 ms; nothing in the editor changed, so that's the machine). Configuring, builds and runs
read their output on their own threads, and the UI gets it a chunk at a time.

## Findings

1. **A project's CMake code is code.** `execute_process` runs anything at configure time, so opening a folder must
   not configure it. CLion asks the same question when a project is opened for the first time.
2. **The plan put profile switching in the toolbar.** CodeMan has no toolbar yet, so it's in the CMake window's
   title for now. Part 2 put the build target in the top bar; the profile joins it with part 3's run
   configurations, as CLion shows "demo | Debug".
3. **Killing `cmake --build` didn't stop the build.** The first Stop Build test took 30 seconds: `cmake` died, but
   Ninja and its `sleep` kept the pipe open, so the reader waited for them. Starting the build as a process group
   (or job) and killing that fixed it, and configures get the same, for `execute_process`.
4. **Program output names places loosely.** Compilers say `error:`; an assertion says `main.cpp:12: check failed`,
   GoogleTest `main.cpp(12): error`, doctest `main.cpp:12: ERROR:`. The Run window matches any `file.ext:line` at
   the start of a line, and only keeps it when the file exists, so a time like `12:30` or a URL isn't one.
