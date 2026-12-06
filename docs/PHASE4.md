# Phase 4: CMake projects, build and run

Status: **done**, in six parts.

- **Part 1: the project model.** Profiles from CMake presets, configuring in the background, targets from CMake's
  File API, and clangd pointed at the build's `compile_commands.json`.
- **Part 2: building.** Build, Rebuild and Clean, for one target or all, from the top bar and the Build menu. Output
  goes to a Build window, where GCC, Clang, MSVC and linker errors are clickable.
- **Part 3: running.** Run configurations (target, arguments, working folder, environment), Run from the top bar,
  and a Run window with the program's output and a line for its input.
- **Part 4: tests.** CTest's tests in a Tests window, grouped by suite, with Run All, Rerun Failed, running one test
  or a group, and each test's output.
- **Part 5: toolchains.** GCC, Clang and MSVC found on the system, and a choice of which one configures.
- **Part 6: projects without CMake.** Makefile projects build and run, with a `compile_commands.json` from make's
  dry run; a folder with only a `compile_commands.json` gives it to clangd.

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

## Tests (part 4)

- **Listing.** `ctest --show-only=json-v1` in the build folder (`src/project/CTest.cpp`), after each configure and
  each successful build, since `gtest_discover_tests`, `catch_discover_tests` and `doctest_discover_tests` list
  tests at build time. A project without `enable_testing()` has no `CTestTestfile.cmake` and no tests. Only trusted
  projects' tests are listed. A test keeps its last result while its name stays.
- **Each test** has its name, command, working folder, labels, whether it's disabled, and where `add_test` (or the
  discover call) is, from CTest's backtrace.
- **Running.**
  - **Run All Tests**, **Rerun Failed Tests** and **Refresh Tests** are in the Run menu; Run All and Rerun Failed
    are in the Tests window's header too, with Stop.
  - Double-clicking a test runs it; double-clicking a group runs its tests.
  - Files are saved and the project is built first (all targets, since CodeMan can't tell which targets the tests
    need). A failed build doesn't run them.
  - Then `ctest -V --no-tests=error -j <cores> [-C <configuration>] [-R ^(name|name)$]` runs in the build folder.
    Names are matched exactly: regex characters in them are escaped.
  - Stop (Ctrl+F2) stops the tests, or the build they wait for. What didn't finish goes back to "not run".
- **Reading results** as they come, from `ctest -V`: "Start 3: name" marks a test running, "3: …" lines are its
  output, and "Test #3: name …… Passed 0.01 sec" its result. Passed, Failed (also exceptions, timeouts, and a
  missing executable), and Skipped (`SKIP_RETURN_CODE`, or disabled).
- **The Tests window** (in the Run menu and View menu), at the bottom:
  - On the left, a summary ("3 tests: 2 passed, 1 failed") and the tree. Tests named `Suite.Test` (GoogleTest's
    names) are grouped under their suite, with the group's status; others are listed alone. Each shows its status
    (a check, an alert, a dash, a clock while queued, a spinner while running) and time.
  - On the right, the chosen test's status, command and output, or all of ctest's output when none is chosen. Places
    in a test's output (`file:line`, relative to its working folder) open on click, as in the Run window.
  - It redraws at most once a frame, however many results arrive.
- **The status bar** says "Running tests…", then "Tests: 2 passed, 1 failed". When tests fail and the window is
  hidden, it opens; otherwise its button gets a dot.

## Toolchains (part 5)

- **Detection** (`src/project/Toolchains.cpp`): `g++` and `clang++` on PATH, plain or versioned (`g++-13`), with the
  C compiler beside each; links to one compiler are one toolchain. On Windows, Visual Studio installations from
  `vswhere`, each with its `vcvarsall.bat`. GCC first, then Clang, then MSVC, newest first.
- **Choosing**: Build > **Toolchains…** lists Default (CMake's choice) and each toolchain, with Ninja's and Make's
  paths. The choice is `cmake.toolchain`, which only the user's settings can set.
- **Configuring with one**: profiles that aren't presets build in `cmake-build-<type>-<toolchain>` (CLion's way: a
  cache keeps its compilers) and pass `-DCMAKE_C_COMPILER` and `-DCMAKE_CXX_COMPILER`. Changing it reconfigures,
  and clangd follows the new folder. A toolchain that's gone falls back to CMake's choice, with a message.
- **MSVC**: its developer environment (`vcvarsall x64 && set`) is captured once on a worker thread and given to
  cmake, builds, tests and programs. This path is written but untested: CodeMan hasn't been built on Windows yet.
- Processes given the same variable twice use the last.

## Projects without CMake (part 6)

- **Which projects** (`src/project/Make.cpp`). A folder with a `GNUmakefile`, `makefile` or `Makefile` (make's
  order) and no `CMakeLists.txt` is a Makefile project. A folder with neither, but with a `compile_commands.json` in
  it or in one of its folders (`build`, `out` and `builddir` first, then the others by name), is a compile commands
  project.
- **Makefile projects** go through the CMake project's states and windows, as a kind of project:
  - **Trust first.** `make -n` still runs `$(shell …)` and `$(MAKE)` lines, so nothing runs until the project is
    trusted, as for CMake. The tool window's banner asks about make, with **Trust and Load**.
  - **Loading** (Reload Makefile Project, in the Build menu; on opening a trusted project; and when the Makefile or
    a file it includes changes) runs make twice, in the project's folder, with `LC_ALL=C`:
    - `make -pRrq .DEFAULT` prints make's database without building anything. Its rules are the targets: the default
      goal first, then in the order the Makefile names them. Files that aren't targets, special targets (`.PHONY`),
      pattern rules, sources, objects and the Makefiles themselves are left out. `MAKEFILE_LIST` says which files to
      watch (without `.d` files, which builds write).
    - `make -n -B -k -w` prints what a full build would run. Each compiler command (GCC, Clang, `cc`, `c++`, cross
      and versioned names, behind `ccache` and the like) becomes a `compile_commands.json` entry per source, in the
      folder from make's "Entering directory" lines and any `cd` before it on the line. Link commands (no `-c`, an
      `-o`) and `ar` commands say what's an executable, a shared or a static library, and where it's written.
  - A target whose name is what a link writes is an executable, with that file as its artifact, so it gets a run
    configuration as a CMake executable does. Libraries are typed the same way; the rest are custom targets.
  - **compile_commands.json** goes in the project's session folder (`<data>/projects/<name>-<hash>/make/`), not the
    project. A project with its own (from Bear, say) keeps that one; language servers get it even before trust,
    since reading it runs nothing.
  - The window (the CMake one, titled **Makefile**) shows both commands, make's errors from the dry run, and
    "Found 4 targets, 1 executable."
  - **Building**: `make -j<cores> -w [target]`; Rebuild adds `-B`; Clean makes `clean`. The program is `make.path`
    from the user's settings, or `make` (or `mingw32-make` when that's all there is). Build output and problems work
    as for CMake: `-w` gives the folders that relative paths start from.
  - Running works as for CMake. Tests don't: they're CTest's, and say so.
- **Compile commands projects** have no build, run or tests. Language servers get the folder with the file. One that
  appears later (a build in `build/`, or `bear -- make`) is noticed through the file watcher, as is one that goes.

The Makefile model is read from make's own database and dry run, so `include`, variables, conditionals and recursive
makes work as make sees them. It's GNU make's format; BSD make isn't read.

## Self-test (133 of 133 pass)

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

Part 4's:

- Adding `enable_testing()` and three tests to `CMakeLists.txt` reconfigures and lists them, with where each was
  added, as three rows and a "Suite" group.
- Run All Tests builds and runs them: one passes, one fails, one is skipped (`SKIP_RETURN_CODE`).
- The failed test's output is shown, with its `main.cpp:3` clickable.
- Part 5: Toolchains lists Default plus each toolchain found; choosing the first configures with its compilers in its
  own folder, and Default goes back to `cmake-build-debug`.
- After fixing the code, Rerun Failed Tests runs only that test (`-R ^(Suite\.fails)$`), and it passes.

Part 6's, when make and a C++ compiler are installed:

- A Makefile project waits for trust; Reload Makefile Project lists its targets (`all` first), with `hello` an
  executable.
- Its `compile_commands.json` is made from the dry run, in CodeMan's data folder, nothing is built, and clangd is
  pointed at it.
- The top bar chooses `hello`'s run configuration. Run builds it with make and runs it.
- A compile error under make is a problem with its file and line. Clean makes `clean`. Running tests says they're
  CMake's.
- In a folder without a build system, a `build/compile_commands.json` that appears is given to the language servers,
  and nothing offers to build.

The unit tests cover presets (inheritance across both files, macros, `$env{}`, conditions, broken files, this
repository's own presets) and reading a File API reply. Part 2 adds the build output parser (GCC, Clang, MSVC,
linkers, make's folders, color codes), the build command, and stopping a process tree. Part 3 adds splitting
arguments, environment variables, keeping configurations in step with the targets, the working folder, places in a
program's output, and passing an environment to a process. Part 4 adds CTest's JSON list, reading `ctest -V` (names
with spaces, long names without dots, exceptions, skipped and disabled tests), the ctest commands, and suite names.
Part 6 adds splitting shell lines into commands, make's database (from GNU Make 4.4.1's output), its dry run (folders,
`cd`, wrappers, continued lines, dependency lines, links, `ar`), the model, make's commands, and finding a Makefile and
a `compile_commands.json`.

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
5. **ctest's result lines are hard to split.** A name can have spaces, and a long one gets no dots before its
   result, so "fail One ....***Failed" can't be split at the first word after the name. The parser only accepts the
   results ctest prints (Passed, Failed…, Skipped, Not Run…, Exception…, Timeout), so the name is what's before.
6. **The self-test's clangd checks are timing-sensitive.** In one of five runs while writing part 4, the call
   hierarchy checks (Phase 3, before any CMake code runs) failed; the other four passed all 119.
7. **A dry run isn't free of side effects.** `make -n` runs lines with `$(MAKE)` so recursive makes can print what
   they'd do, and `$(shell …)` runs as the Makefile is read. That's why a Makefile project waits for trust like a
   CMake one, even though CodeMan only asks make what it would do.
8. **make's database is in hash order.** Targets would show in a random-looking order, so they're sorted by where
   the Makefile names them, with the default goal first, as you'd read the file.
