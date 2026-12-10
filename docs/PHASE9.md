# Phase 9: Packaging, CI and release

Status: **written**: all five parts are in. Not yet tried, as they need other machines or a push: the macOS and
Windows packages and crash handlers, signing and notarization, and the release and benchmark workflows themselves
(each part says what was tried).

The goal is a CodeMan someone can download and install like any other app, that tells them when there's a newer
one, keeps a record when it crashes, and has CI watching how fast it starts and types.

Decisions (December 2026):

- **CodeMan is MIT licensed**, like the kit (`LICENSE`). What it builds in is listed in `THIRD_PARTY_NOTICES.md`,
  and each package carries both, with the full license texts.
- **Two of each package**, as [TOOLS.md](TOOLS.md) decided: a small one that downloads tools on first use, and a
  full one (`codeman-full-…`) with the language servers, debug adapters, Gradle, Maven and a JDK inside.

## Parts

- **Part 1: Packages.** A version, an icon and an About box; what's installed where on each platform; a `.tar.gz`
  and an AppImage for Linux, an app bundle in a `.dmg` for macOS (signed and notarized when CI has the keys), an
  MSI and a `.zip` for Windows; the full variants; a CI job that builds them all from a `v*` tag and makes a
  release.
- **Part 2: Update checks.** Asking, now and then, whether there's a newer release, and saying so; never
  downloading or installing on its own.
- **Part 3: Crash reports.** A crash is written to a file in the data folder; at the next start the user sees it and
  chooses whether to report it, as a GitHub issue filled in for them (decided December 2026: no server of our own).
- **Part 4: Benchmarks in CI.** Startup time and typing latency measured in CI, so a regression shows up.
- **Part 5: Docs for users.** Getting started, keymaps, and writing an extension (the SDK's guide, linked).

## Packages (part 1)

- **The version** is `project(CodeMan VERSION …)` in `CMakeLists.txt`, now 0.1.0, generated into
  `codeman/Version.hpp`. `codeman --version` prints it (not on Windows, where it's a GUI program with no console to print to), and Help >
  About shows it with the renderer. CI's packages
  between releases add the commit (`CODEMAN_BUILD_ID`). A release tag must be `v` and that version, or the release
  workflow stops.
- **The icon** (`packaging/codeman.svg`: a C around a text caret) is drawn at build time by `cm-make-icons`, with
  the lunasvg and miniz the build already has, into PNGs from 16 to 1024 px, an `.ico` (PNG entries) and an `.icns`
  (PNG entries), so no runner needs image tools. The window's own icon is drawn from the same SVG, built in, at
  start (Linux and Windows show it in the taskbar). On Linux the app id is `com.mr0btain.CodeMan`
  (`SDL_SetAppMetadata`), which the desktop entry is named for, so the window is matched to it. On Windows the
  `.ico` and the version are in the executable's resources.
- **What's installed where** (`cmake/Packaging.cmake`, all in the `codeman` install component: the dependencies have
  install rules of their own, headers and static libraries, that a package mustn't carry):
  - Linux, laid out as `/usr` is: `bin/codeman`, the desktop entry, icons (hicolor, every size and the SVG) and
    AppStream metadata under `share/`, the licenses in `share/doc/codeman`, and the full package's tools in
    `lib/codeman/tools`. The app looks there when it's in a `bin` folder (`defaultBundledToolsRoot`).
  - macOS: `CodeMan.app`, made at install from the plain executable (so the build folder, the self-test and CI keep
    `src/app/codeman`), with `Info.plist`, the `.icns`, the licenses and the tools in `Contents/Resources`.
  - Windows: `codeman.exe` with the licenses and `tools\` beside it.
- **Licenses.** CodeMan is MIT (`LICENSE`). `THIRD_PARTY_NOTICES.md` lists what's built in, and each package carries
  every project's own license text in `licenses/`, taken from its source at configure time; a missing one fails the
  configure rather than ship without it.
- **The packages** (`cpack` in the build folder):
  - Linux: a `.tar.gz` (CPack), and an AppImage from the same install tree (`packaging/linux/make-appimage.sh`,
    with appimagetool 1.9.1 and the type2 runtime 20251108, pinned by SHA-256). Linux packages link libstdc++ and
    libgcc statically (`CODEMAN_STATIC_RUNTIME`) and are built on Ubuntu 22.04, so they need glibc 2.35 or newer
    and nothing else but the system's OpenGL, X11 or Wayland libraries, which SDL loads when it starts.
  - macOS: a `.dmg` with the app and a link to Applications.
  - Windows: an MSI (WiX 5; a Start menu shortcut, and an upgrade code that never changes, so a newer CodeMan
    replaces the one installed) and a `.zip`.
- **Small and full.** `-DCODEMAN_BUNDLE_TOOLS=ON` makes install run `cmake/BundleTools.cmake` into the tools folder,
  for `CODEMAN_TOOLS_PLATFORM`, so the package is `codeman-full-<version>-<platform>`. A macOS app is universal, but
  its tools aren't: there are two full `.dmg`s, one per architecture. `CODEMAN_TOOLS_ONLY` and `CODEMAN_TOOLS_JDK`
  narrow it down, for trying it out.
- **Signing** (`packaging/sign.cmake`, run by CPack between installing and packing) happens only when the
  environment holds the keys: on macOS every Mach-O file in the bundle (the full package's tools too) and then the
  bundle are signed with the hardened runtime and `packaging/macos/entitlements.plist` (JIT, which wasmtime and the
  JDK need); on Windows `codeman.exe` is signed with signtool. CI then signs the `.dmg` and notarizes and staples
  it, and signs the MSI.
- **The release workflow** (`.github/workflows/release.yml`): from a `v*` tag, or by hand to try it, builds each
  platform once, packs the small package, re-configures with the tools and packs the full one (the binary is the
  same), and for a tag makes a GitHub release with every package and a `SHA256SUMS`. The tools' downloads are cached
  between runs.

Tried for real (December 2026, linux-arm64): the install tree (desktop entry and AppStream metadata pass
`desktop-file-validate` and `appstreamcli validate`), the `.tar.gz`, which unpacked and ran, a full install with
CodeLLDB and java-debug bundled into `lib/codeman/tools`, and an AppImage that started and drew the welcome screen.
The icons were checked by reading them back (7 sizes in the `.ico`, 11 entries in the `.icns`). The self-test opens
About and checks the version and that OK closes it (309 of 309 pass). Not tried: the macOS and Windows packages, signing,
notarization, and the release workflow itself, which needs a push to run; nor a full package with every tool.

## Update checks (part 2)

- **Where the answer comes from**: the release feed, `CODEMAN_UPDATE_URL` at configure time (in
  `codeman/Version.hpp`), by default GitHub's latest release for `Mr0btain/CodeMan`. Its JSON gives the tag
  (`v0.2.0`) and the release's page. Drafts and prereleases aren't latest releases, and are refused anyway. A tag that
  isn't a plain version, or a page that isn't https, is refused, as the version is shown and the page is opened.
  Fetched with the system's curl, as JDK lists are (`fetchText`), on a thread of its own.
- **When**: 10 s after starting, if a day has passed since the feed last answered (`<data folder>/updates.json`; a
  clock set back counts as a day), and whenever the user picks **Help > Check for Updates…**. `updates.check` (on
  by default; only the user's own settings can set it, like `tools.download`) turns off the daily check, not the
  command.
- **What's said**: "CodeMan 0.2.0 is out (this is 0.1.0)." with **Download**, which opens the release's page in the
  browser; nothing is downloaded or installed. A daily check says a version once (`updates.json` remembers it);
  Check for Updates always answers, with the newest, "is the newest version", or why it couldn't check. A daily
  check that fails says nothing and is tried at the next start.
- **Versions** compare by their numbers (0.10 after 0.9, 1.0 the same as 1.0.0), and a version with a suffix
  (1.0.0-rc1) comes before the same one without.

Tested: unit tests for the feed's JSON, versions and the remembered state; the self-test runs Check for Updates
against a feed file standing in for GitHub's (a newer version, said once; then the same version as this one). The
real feed answers 404 until the first release is published, so until then Check for Updates says it couldn't reach
it. The self-test and benchmark turn the daily check off, so they never ask the real feed.

## Crash reports (part 3)

- **Writing one** (`src/core/CrashReports.cpp`, installed first thing in `main`, before the window): on Linux and
  macOS, handlers for SIGSEGV, SIGBUS, SIGFPE, SIGILL and SIGABRT, on a stack of their own (so a stack overflow is
  reported too); on Windows an unhandled-exception filter, and abort. An exception nobody caught goes through a
  terminate handler that keeps what it said, then aborts. The report is
  `<data folder>/crashes/crash-<time>-<pid>.txt`, readable by the user only: the version (and build id), the system,
  the signal or exception (and the faulting address, for a fault the kernel raised), the exception's message, and
  the stack. The POSIX handler only does what's safe in one: everything is prepared at start, it writes with
  `write()`, and `backtrace()` is called once at start so it doesn't load libgcc mid-crash. Then the default action
  runs, so the system still sees the crash (exit status, core file).
- **The stack** is each frame's module and offset (`codeman(+0x8b4090)` on Linux, `codeman.exe+0x…` on Windows).
  Packages are stripped, so the release workflow keeps each platform's unstripped program (and on Windows a PDB,
  from `/Zi` in release builds) as a CI artifact for 90 days, to read them with: `addr2line -f -C -e codeman 0x…`
  on Linux, `atos` on macOS.
- **At the next start**, after the project opens: "CodeMan quit unexpectedly", with **Report on GitHub**, **Open
  Report** and **Don't Send**. Reporting opens a new issue at `CODEMAN_ISSUES_URL` (the homepage's `/issues/new`)
  in the browser, its title the signal and its body the report, with a line for what the user was doing. The user's
  home folder is written as `~`, and the URL is kept under 8,000 characters by cutting the stack from its far end,
  saying so. Nothing is sent by CodeMan: the user reads, changes and submits the issue on GitHub. Any choice (or
  closing it) marks every unshown report shown (`.seen.txt`); the newest 10 are kept.

Tested: unit tests crash a forked child for real (SIGSEGV, and an exception thrown on a thread) and read its report,
and check the issue URL (encoding, `~`, the cut). By hand: the real app, sent SIGSEGV, wrote its report and died of
it; its offsets resolved to source lines with addr2line; at the next start it offered the report. The self-test
offers a planted report and checks Don't Send. Not tried: macOS and Windows (the Windows handler hasn't been
compiled yet), and a report through Report on GitHub in a browser.

## Benchmarks in CI (part 4)

- **`codeman --bench [lines] [--bench-json out.json]`** now measures, in the whole workbench (the scratch project,
  frames not waiting for vsync):
  - **startup**: from the process's static initialization to the window, and to the welcome screen's first frame;
  - **opening**: a project, and a 2,000-line C++ file, each to its first frame;
  - **typing** in that file, mid-way: 200 keystrokes (text, and a Return every 40, which indents), each timed from
    its SDL event being queued to the end of the frame that shows it, as a keyboard's would be; and how long each
    takes to be highlighted (the worker's reparse done). If the text doesn't arrive in the file the benchmark fails,
    so a lost focus can't make it look fast;
  - **typing in the big file** ([lines], default 1,000,000, highlighted): 100 keystrokes;
  - **scrolling** the big file, as before.
- **`tests/bench-report.py`** (Python's standard library only) turns a run's JSON into a table of what's watched:
  this run, the baseline and the change, and each metric's budget. More than 50% and 3 ms slower than the baseline
  is a warning (an annotation on the run); over a budget (`tests/bench-budgets.json`, per platform) fails.
- **CI**: Linux runs the app's benchmark after its self-test, under Xvfb with Mesa's software renderer. The baseline
  is the last run on `main`, kept in the Actions cache per preset and architecture (`bench-…`); pull requests read
  `main`'s. The table goes in the job's summary, and `out/bench.json` in its artifact. macOS and Windows run it too,
  best effort, with the table but no budgets.

Release build on this machine (arm64, a GPU), three runs: startup to the first frame 450–460 ms (about 400 of it
before the window is up); a keystroke to its frame 1.9–2.1 ms median, 6–8 ms at the 95th; highlighted 17 ms median;
typing in the 1,000,000-line file 3–4 ms median; scrolling it 2–5 ms a frame median. **The budgets are first
guesses**, 10 to 25 times these, as CI's software renderer hasn't been measured yet: tighten them once CI's own
numbers are in. Not tried: the CI steps themselves (they need a push), macOS and Windows.

## Docs for users (part 5)

- **`docs/user/`**, linked from the README, which now starts with what CodeMan does and where to download it:
  - `getting-started.md`: the packages and installing them, the first start and New Project, trusting a project,
    getting around, the languages and their tools, building, running, debugging and testing, git, the data folder,
    update checks and crash reports, uninstalling;
  - `keymap.md`: every default shortcut on Windows and Linux and on macOS, by menu, with the command ids, and how to
    change them in `keybindings`;
  - `settings.md`: every setting, its default, and which ones only the user's own settings can set;
  - `extensions.md`: installing, permissions and managing, and writing one, which links to the SDK's guide.
- **They're tested** (`tests/docs_tests.cpp`), so they can't drift from the code: `keymap.md`'s table must list
  exactly `Keymap::defaults()` for this platform (on macOS, its macOS column), `settings.md` must name every
  default setting, and every relative link in the user docs and the README must lead to a file. Breaking a row or a
  setting on purpose fails them.
- **Fixed on the way**, from checking what the docs say against what the code does:
  - **A project's settings could change shortcuts**, so a cloned `.codeman/settings.json` could put Trust Project
    or Push on `Ctrl+S`. `keybindings` is now read from the user's own settings only, like every setting that can
    make something run. The self-test checks it.
  - **The Settings dialog's Done did nothing**, and Open settings.json left the dialog over the file: the same bug
    About's OK had in part 1 (a dialog's action must close it). The self-test now opens Settings and clicks Done.

## Findings

- **About's OK button never closed it**, since Phase 1: a kit dialog's actions don't close it themselves (the kit's
  own `confirm()` closes in each action), and About's did nothing. Escape and a click outside did. Found by the
  self-test's new check.
- **The kit's dialog sizes its height short** for a description of more than two lines: the actions are clipped and
  a scroll bar shows. About is kept to two lines; the fix belongs in the kit.
- **The same build varies by 2x from run to run** on this laptop: scrolling took 2.2, 3.3 and 4.9 ms a frame
  (median) in three runs back to back, the clocks and heat changing under it. So a slowdown against the baseline is
  only a warning, at 50% and 3 ms, and only a budget fails CI.
- **Highlighting catches up about 17 ms after a keystroke**, steadily, in a 2,000-line file: close to a frame at
  60 Hz, so an edit's new colours show a frame after its text.
- **A flaky self-test check**: "Resume runs to the end" failed once in two runs here, with the exit code in the
  debugger's console but not yet the program's output ("area 12"): gdb's output can come after its exit event. It
  waits for the session to end, not for the output; it predates Phase 9.
