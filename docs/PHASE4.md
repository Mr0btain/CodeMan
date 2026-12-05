# Phase 4: CMake projects, build and run

Status: **in progress**. Part 1 is done.

- **Part 1: the project model.** Profiles from CMake presets, configuring in the background, targets from CMake's
  File API, and clangd pointed at the build's `compile_commands.json`.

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

## Self-test (99 of 99 pass)

The Phase 3 checks pass. These are new, and run when cmake is installed:

- A CMake project isn't configured until it's trusted. Nothing is written in the project before then.
- Reload CMake Project configures it, and the `demo` target comes from the File API, with its source.
- The output is in the CMake window, ending with "Found 1 target".
- Language servers are pointed at the build's `compile_commands.json`.
- clangd starts with `--compile-commands-dir` for the build folder (when clangd is installed).
- Changing `CMakeLists.txt` on disk reconfigures it through the file watcher, and the new target shows.
- A CMake error fails the configure, the error is in the output, and the last model stays.
- The session keeps the trust and the profile.

The unit tests cover presets (inheritance across both files, macros, `$env{}`, conditions, broken files, this
repository's own presets) and reading a File API reply.

## Performance

Unchanged: 1.39 ms per scroll frame and 155 ms to the first frame on the 1,000,000-line benchmark. Configuring
runs on its own thread, and the reply is read there too.

## Findings

1. **A project's CMake code is code.** `execute_process` runs anything at configure time, so opening a folder must
   not configure it. CLion asks the same question when a project is opened for the first time.
2. **The plan put profile switching in the toolbar.** CodeMan has no toolbar yet, so it's in the CMake window's
   title for now. It moves next to Build and Run when part 2 brings those.
