# Phase 6: Terminal, VCS and search

Status: **done**. Parts 1 to 5 are done.

- **Part 1: the Terminal window.** libvterm and a pseudo-terminal, the user's shell in tabs, colors, scrollback,
  selection and the clipboard, and links to `file:line` in the output.
- **Part 2: git status.** Changed-line markers in the gutter, file colors in the project tree and tabs, and the
  branch in the status bar.
- **Part 3: committing.** A Commit window (stage, unstage, commit, amend) and a side-by-side diff viewer.
- **Part 4: branches and history.** Switching and creating branches, the log, blame annotations, fetch, push and
  pull.
- **Part 5: getting around.** Go to class and symbol, and recent locations.

## The Terminal window (part 1)

![The Terminal window](phase6/terminal.png)

- **The pseudo-terminal** (`src/terminal/Pty.cpp`). `forkpty` on Linux and macOS; ConPTY (`CreatePseudoConsole`,
  Windows 10 1809 and later) on Windows. The program sees `TERM=xterm-256color`, `COLORTERM=truecolor` and
  `TERM_PROGRAM=CodeMan`. A resize sends the new size (SIGWINCH). Closing a tab hangs up its shell (SIGHUP) and
  kills it if it's still there half a second later. The shell's current folder is read from `/proc/<pid>/cwd` on
  Linux and `proc_pidinfo` on macOS, so links resolve after a `cd`; Windows uses the folder it started in.
- **The emulation** (`src/terminal/TerminalScreen.cpp`). libvterm 0.3.3 (MIT, the one Neovim uses), built from its
  release tarball at a pinned SHA-256. It keeps the screen, the alternate screen of full-screen programs, and
  reflows text on a resize. CodeMan keeps the scrollback: lines that scroll off the top, without their trailing
  blanks, up to `terminal.scrollback` (10,000). Keys, pasted text (bracketed when the program asks), the mouse, and
  the answers to a program's queries go back to it.
- **A session** (`TerminalSession`). A thread reads what the program writes and wakes the UI once until it's taken,
  so a flood of output costs one frame, not one wake-up per read.
- **Drawing** (`<cm-terminal>`, `src/ui/TerminalElement.cpp`). A grid of cells in the code font. A row's glyphs are
  made once and cached by the row's content, so scrolling output only builds the new row. Backgrounds, reverse
  video, underline and strike-through are quads. ANSI colors 0–15 come from the kit's terminal palette (red is its
  danger color, green success, yellow warning, blue accent); 16–255 are xterm's, and 24-bit colors are drawn as
  given. Bold is the bright version of its color. The cursor is a block when the terminal has the focus and an
  outline when it doesn't.
- **Keys.** The terminal takes keys before the IDE: Escape is vim's, and Ctrl+letter is the shell's (Ctrl+P is its
  history, not Go to File), whatever the keymap says. The IDE keeps tool-window shortcuts (Alt+F12, Alt+1...),
  Search Everywhere, Go to File, Settings and Quit, and every Cmd shortcut on macOS. AltGr (Ctrl+Alt) types its
  character.
- **The clipboard.** Dragging selects; a double click selects a word, a triple click a line. Ctrl+Shift+C copies and
  Ctrl+Shift+V or Shift+Insert pastes (Cmd+C and Cmd+V on macOS). Ctrl+C copies when there's a selection, and is the
  interrupt otherwise. A wrapped line copies as one line. Pasted text loses its control characters other than tab
  and line breaks, so an ESC in copied text can't end a bracketed paste early and have the shell run the rest.
- **Scrolling.** The wheel and Shift+Page Up or Down scroll back. Scrolled back, the view stays on the same text as
  output comes; typing goes back to the bottom. With a full-screen program up, the wheel goes to the program, as
  mouse buttons 4 and 5 if it asked for the mouse, or as arrow keys if not (less and man scroll).
- **Links** (`src/terminal/Links.cpp`). `path:line:column`, `path(line,column)` (MSVC), plain file names with a folder
  or an extension, and `http`, `https` and `file` addresses. A file reference is a link only if the file exists,
  relative to the shell's folder now. Network and device paths (two separators of either kind first, as `\\server\share`, `//server`, `/\server`, `\\?\`; on Windows any root that isn't a drive letter), checked again after joining with the shell's folder, are never links: looking one up on
  hover would contact the server, and on Windows send it the user's credentials. Under the mouse it's underlined and the cursor is a hand; a click opens the
  file at the line. Only `http` and `https` addresses go to the browser; a `file://` address opens in the editor
  if it names an existing local file, and is never handed to the system's opener, which could run a program.
- **Tabs.** Alt+F12 (and View > Terminal) shows the window and starts a shell in the project's folder. `+` in the tab
  row, or View > New Terminal Tab, starts another: "Local", "Local (2)". A tab's name becomes the title its shell
  sets. A tab closes when its shell exits, as in IntelliJ, and the window hides when the last one does; a middle
  click closes a tab too. Closing the project ends its shells.
- **Settings.** `terminal.shell`: the program and its arguments (empty: `$SHELL`, or `-l` on macOS so the profile's
  PATH is there; on Windows `pwsh`, then `powershell`, then `%COMSPEC%`). Only the user's own settings can set it, as
  with every setting that says what runs. `terminal.scrollback`: lines kept, 100 to 1,000,000.

## Git status (part 2)

![Changed lines, file colors and the branch](phase6/git-status.png)

- **Git** (`src/vcs/Git.cpp`). The `git` executable, as the plan decided: `git.path` from the user's own settings,
  or `git` on PATH. Every command runs with `--no-optional-locks` (so CodeMan never holds the index lock while the
  user runs git), `core.fsmonitor=false`, `core.quotePath=false`, `GIT_TERMINAL_PROMPT=0` and `LC_ALL=C`.
- **The repository** is the one the project's folder is in, which may be a folder of a bigger one. A worktree's
  `.git` file is followed to its git folder.
- **Status** is `git status --porcelain=v2 --branch -z`: the branch (or the commit, when HEAD is detached), its
  upstream and how far ahead and behind it is, and each file's change. An untracked folder is one entry, and the
  files in it count as untracked. Status is read on a worker thread when the project opens, after a save, and when
  the project's files or anything in `.git` changes on disk, 300 ms after the last change. So a commit, a checkout or
  staging done in the terminal shows within a moment.
- **Colors.** File names in the project tree and in editor tabs are colored by their change: modified and renamed
  in the accent color, added green, untracked in the warning color, conflicted red.
- **The branch** shows in the status bar with a branch icon; "No commits" before the first.
- **Changed lines** (`src/vcs/LineDiff.cpp`). Each open file's text is compared with HEAD's (`git cat-file blob
  HEAD:path`, read once per HEAD) by a Myers line diff, after the lines both share at the start and end are set
  aside. A bar between the line numbers and the fold markers marks added lines (green) and changed ones (blue); a
  grey wedge marks where lines were deleted. The markers follow typing, not saving: they're found again when a tab's
  text changes. A file added to git but not committed is all added; an untracked one has no markers. Past 1,000
  differences the diff stops looking and marks the rest as one change. Lines are compared without a trailing `\r`,
  so a CRLF checkout doesn't look changed.
- **Safety.** A folder that came as an archive can have a `.git` whose config makes `git status` run a command. The
  repository's own config (`.git/config`, `config.worktree`, and a worktree's main config) is read first, by git
  itself (`git config --file … --list --null`, which runs nothing), so what's checked is what git would use; a file
  git can't read blocks git too. Every command then names that git folder (`--git-dir`, `--work-tree`), so git can't
  pick up another one (from `GIT_DIR` or a parent folder). Because naming it skips git's own ownership check, git
  first finds the repository itself (`git rev-parse --absolute-git-dir`, without network or fsmonitor): one it
  refuses (`safe.directory`: owned by another user), or where it finds another git folder, isn't used. And git reads
  never reach a remote: no transport (`protocol.allow=never`) and no partial clone's lazy fetch
  (`GIT_NO_LAZY_FETCH`), either of which would run the repository's ssh or upload-pack commands. If it has a
  filter command (`filter.*.clean`, `smudge` or `process`, except Git LFS's exactly as `git lfs install` writes
  them) or includes another config file, git isn't run there, and CodeMan says which setting and to check
  `.git/config`. Status ignores submodules (`--ignore-submodules=all`): each is a repository with its own config,
  not checked, so their changes don't show yet. `core.fsmonitor` is
  turned off on every command line instead, and HEAD's text comes from `git cat-file`, which runs no filters.

## Committing (part 3)

![The Commit window](phase6/commit.png)

- **The Commit window** (`src/app/CommitView.cpp`; View > Commit, Alt+0, in the left dock) lists git status in
  three groups: Staged, Changes and Unversioned Files. A file staged and changed again shows in both. Each row has
  the file's icon, its name colored by its change, its folder, git's letter for it (M, A, D, R, U, ?) and a + to
  stage it or a − to unstage it. Each group's header has Stage All or Unstage All. Up and Down move, Space stages or
  unstages the selected row, and Enter or a double click shows its diff.
- **Staging** is `git add -A -- paths`, so new, changed and deleted files stage the same way. **Unstaging** is
  `git restore --staged -- paths`, or `git rm --cached` before the first commit, when there's nothing to restore
  from. Paths are literal (`--literal-pathspecs`), so a file named `*.txt` is that file only.
- **Committing.** The message box takes several lines; Commit (or Ctrl+Enter in the box) needs a message, and
  something staged unless it amends. It runs `git commit --cleanup=strip -F -` with the message on stdin, so a
  message can say anything, and lines starting with `#` are dropped as git does. Files are saved first. Amend
  replaces the last commit; turned on with an empty box, it fills in the last commit's message. A failed commit
  shows git's own words: a hook's refusal, or that git needs `user.name`. Git > Commit… (Mod+K) opens the window
  at the message box.
- **The repository's own commands.** Committing runs hooks (`.git/hooks`, or `core.hooksPath`) and, if the
  repository's config says so, a signing program. A folder from someone else can carry both. So before committing,
  CodeMan lists every program in the hooks folder git uses (`git rev-parse --git-path hooks`), and any
  `core.hooksPath`, `hook.*`, or signing program or command (`gpg.program`, `gpg.ssh.defaultKeyCommand`, ...) in
  the repository's own config. If there are any, it asks: Cancel, Commit Without Them (hooks off, nothing signed,
  git's default signing programs, `--no-verify`), or Run Them. The answer is kept with the project's session, in
  CodeMan's data folder, for exactly what was shown (the settings' values, and each hook's path and a hash of its
  text), so a changed hook is asked about again. Staging and unstaging never run hooks (writing the index would
  otherwise run `post-index-change`), and no git command checks signatures (`log.showSignature=false`), which
  would run the signing program.

![The diff viewer](phase6/diff.png)

- **The diff viewer** (`src/app/DiffView.cpp`) takes the editors' place until it's closed (Escape, or its ×). Two
  read-only editors, with the file's highlighting, side by side: lines removed shaded red on the left, added green
  on the right, changed blue on both, and a rule where one side has nothing. The sides scroll together, line for
  line, mapped through the changes. F7 and Shift+F7, or the arrows in its header, go to the next and previous
  change; the header says which ("2 of 3 changes").
- **What it compares.** A staged row: HEAD against what's staged. A changed row: what's staged (or HEAD) against
  the file on disk (a symlink as its target's name, as git stores it; over 16 MB, not shown). An unversioned one:
  nothing against the file. Git > Show Diff: HEAD against the active editor's
  text, saved or not. Texts are read with `git cat-file` on git's worker thread.

## Branches and history (part 4)

![The Git window](phase6/log.png)

- **The Git window** (`src/app/GitLogView.cpp`; View > Git, Alt+9, in the bottom dock) lists the commits of every
  branch, remote branch and tag, newest first (`git log --branches --remotes --tags HEAD`), 300 at a time with Load
  more at the end. Each row has the commit's branches and tags as chips (HEAD's branch in the accent color, other
  local branches green, remote ones grey, tags yellow), its subject, author and date ("Today 14:03", "Mar 4",
  "Mar 4, 2025"). The filter matches the subject, the author, a hash's start, or a branch or tag name. It's read
  when the window shows and again when HEAD or the branch changes, after a fetch, pull or push, or with its Refresh.
- **A commit's details** are on the right: the whole message, the author and email, the date and the hash, and the
  files it changed against its first parent (`git diff-tree --name-status -M`; everything, for the first commit),
  renames with where they came from. A double click or Enter on a file shows its diff: the parent's text against the
  commit's, both read with `git cat-file`.

![Blame in the gutter](phase6/blame.png)

- **Blame.** Git > Annotate with Git Blame puts each line's date and author in a column left of the line numbers.
  It's `git blame --porcelain --contents -` with the editor's text on stdin, so unsaved edits count. As the text
  changes, the blamed text's lines are followed with the line diff: an unchanged line keeps its commit, and a new or
  edited one has none. A commit or a checkout runs it again. A click on a line's annotation shows its commit in the
  Git window. Annotate again takes the column away.

![The branches popup](phase6/branches.png)

- **Branches.** A click on the branch in the status bar, or Git > Branches… (Ctrl+Shift+`), opens a popup: New
  Branch…, Fetch, Pull and Push, then the local branches (the current one marked, with its upstream and how far ahead
  or behind) and the remote ones, filtered as you type. Choosing a local branch switches to it (`git switch`);
  choosing a remote one switches to the local branch of its name if there is one, or makes one that tracks it
  (`git switch --track`). New Branch… asks for a name, checks it as git would (`check-ref-format`'s rules, and no
  leading `-`), and makes it at HEAD and switches to it (`git switch -c`). Files are saved first. When git refuses
  (changes that would be overwritten), its words are shown. Submodules aren't touched (`--no-recurse-submodules`).
- **Fetch, pull and push** (Git menu; Pull is Ctrl+T, Push Ctrl+Shift+K). Fetch is `git fetch --all --prune`; pull is
  `git pull --no-edit`, merging or rebasing as the user's git config says; push is `git push`, or for a branch with
  no upstream, `git push -u` to `origin` (or the only remote), so it tracks it after. They're the only commands
  allowed to reach a remote, and run on a thread of their own, so a slow remote never holds up status. The status
  bar says what's running and shows the commits to push and to pull (arrows with counts); Git > Stop Fetch, Pull or
  Push ends it. No submodule is fetched or pushed. git runs in a session of its own, with no terminal: ssh can't
  stop to ask for a passphrase on the one CodeMan was started from (an ssh agent or an askpass program works), and
  `GIT_TERMINAL_PROMPT=0` stops git asking for a password. Every git command runs with no editor
  (`GIT_EDITOR=:`), so a merge takes git's own message.
- **The repository's own commands, for every operation.** Part 3's question before a commit now covers each
  operation (`operationCommands` in `src/vcs/Git.cpp`). Every operation: any program in the hooks folder git uses,
  `core.hooksPath`, and hooks defined in config (`hook.*`). Commit, pull (a merge commit) and push
  (`push.gpgSign`): signing programs. Fetch, pull and push: credential helpers, `core.sshCommand`, `core.gitProxy`,
  `core.askpass`, `core.alternateRefsCommand` (which fetch runs to list an alternate's refs), a remote's
  `uploadpack` or `receivepack`, and `protocol.*.allow` (which could let a remote's address run a command). Pull:
  merge drivers. Each answer is kept for exactly what was shown (the latest 16 answers, with the project's
  session). "Switch, Push, ... Without Them" turns hooks and signing off; it isn't offered when what was found
  decides how git connects or merges, or is a hook defined in config, which no setting turns off.

## Getting around (part 5)

![Go to Class](phase6/goto-class.png)

- **The project's symbols** (`src/syntax/SymbolIndex.cpp`). After each scan of the project's files, a worker thread
  parses every file whose language has an outline query (C, C++, CMake so far) and keeps what the query finds:
  classes, structs, enums, unions, type aliases, concepts, namespaces, functions, fields, macros and CMake targets.
  Each one's container is the types and namespaces holding it (`shapes::Point`). A file whose size and modification
  time haven't changed keeps what was found before, so a change on disk reparses only that file. Files over 4 MB are
  left out. It needs no language server, so it works before clangd has indexed anything, and without it.
- **Go to Class** (Ctrl+N) lists types; **Go to Symbol** (Ctrl+Alt+Shift+N) lists everything. Names are fuzzy
  matched, exact names first, then names that start with what's typed. `Outer::name` (or `Outer.name`) matches the
  container too. Each row says what it is, where it's held and its file and line. Choosing one opens the file with
  the caret on the name, and Back returns.
- **A language server's symbols too.** While a server that answers `workspace/symbol` is running (clangd), what's
  typed is asked of it as well, and its answers are merged in when they arrive. They're kept to the project's own
  files (a server knows the system's headers too) and to the container typed, and a symbol both found is listed
  once.
- **Search Everywhere** (Double Shift) shows a few classes and symbols after the files.

![Recent Locations](phase6/recent-locations.png)

- **Recent Locations** (Ctrl+Shift+E) lists the places worked in, newest first, each with its line of code in the
  code font and its file and line. A place is kept when an edit is made there (marked "changed"), when the caret
  leaves a file, or when it jumps more than ten lines within one. Places within three lines of each other are one
  place. They move with the lines above them as the text changes. Typing filters by the code or the file name;
  Ctrl+Shift+E again shows the changed places only, as in IntelliJ. The latest 60 are kept with the project's
  session.

## Self-test (232 of 232 pass)

The Phase 5 checks pass. These are new in part 5 (they run with or without git):

- Go to Class finds both `Point` structs, one as `struct · shapes · src/shapes.cpp:3`, and choosing it puts the
  caret on the name.
- Go to Symbol finds `shapes::area` and only that one, after clangd's answers have had time to arrive.
- Go to Class doesn't list functions.
- A class in a file written to disk later is found once the file's there.
- Recent Locations lists the place looked at last first, then the edit in `main.cpp`, marked changed; again, it
  keeps to the changed places; choosing one goes there; and a place moves down when lines are added above it.

The sample repository has its own `user.name` and `user.email`, so commits made from the Commit window (and the
pictures) show nobody's name. These are new in part 4:

- The Git window lists the four commits, newest first, with HEAD's branch on the first.
- Down selects the commit before; its changed file is listed, and its diff is the parent against the commit.
- The filter finds a commit by its subject.
- Annotate shows each line's date and author; a line typed at the top has none and the rest move down with the text.
- Showing a line's commit selects it in the Git window; Annotate again takes the column away.
- New Branch makes `part4` and switches to it; the branches popup lists it as current, and choosing `main`
  switches back.
- Push sends `main`, which has no upstream, to a bare `origin` and tracks it. A commit pushed from another clone shows
  as one to pull after Fetch (the status bar's down arrow), and Pull brings it in.
- A `pre-push` hook is asked about, and Push Without Them pushes without running it.

These are new in part 3, in the same repository:

- The Commit window lists the changed `main.cpp` and the unversioned `notes.txt`; a click on the row's + stages it.
- Commit is off without a message and on with one.
- A staged file's diff shows HEAD against the staged text: one added line, shaded. Closing it brings the editors
  back.
- Show Diff compares the editor's unsaved text with HEAD; F7 goes to the second change and Escape closes.
- Commit commits what's staged with the message (body and all) and clears the box; Amend then fills in that message.
- A `pre-commit` hook in the repository is asked about first, and Commit Without Them commits without running it.

These are new in part 2. They make the sample project a git repository first, and are
skipped where there's no git:

- The branch (`main`) shows in the status bar.
- An unchanged file has no markers. A line typed at the top is marked added and a line changed further down is
  marked changed, before saving. Deleting a line marks where it was.
- Saved, the file is modified in git and its tab's name is colored; a file written to disk shows as untracked; the
  project tree colors `main.cpp`.
- A commit made with git outside CodeMan clears the colors and the markers, and a branch switched to outside
  CodeMan (`feature`) shows in the status bar.
- A repository whose `.git/config` has a filter command isn't read, says which setting, and the branch is hidden.

These are new in part 1. They use a plain `sh` with a `$ ` prompt, so they're the same on
every machine and the screenshot shows nobody's prompt.

- Alt+F12 opens the Terminal with one shell, in the project's folder, with the keyboard focus.
- What's typed runs in the shell (`echo hello-$((6*7))` prints `hello-42`).
- Colors come through: `\033[31m` is ANSI red, and the text after a reset has the default color.
- `src/main.cpp:1` in the output is underlined under the mouse, and a click opens the file.
- Ctrl+C interrupts `sleep 30`. Ctrl+P stays in the terminal (Go to File doesn't open), and so does Escape.
- New Terminal Tab starts a second shell, "Local (2)"; `exit` in it closes the tab.
- Alt+F12 in the focused terminal hides the window, and its shell keeps running.

The unit tests in `tests/vcs_tests.cpp` cover the line diff (added, changed, deleted, several changes, from and to
nothing, CRLF, the edit limit, repeated lines), status parsing (every record kind, renames, conflicts, untracked and
ignored folders, ahead and behind, a detached HEAD, no commits), the config check (LFS allowed, a filter command and
an include found), and a real repository: status, HEAD's text of a file and of a dotfile, and none for an untracked
one. For part 3 they cover staging and unstaging (a file named `*.txt`, before and after the first commit, a deleted
file, the staged text), that staging runs no `post-index-change` hook, and what a commit would run: a hook found and
`gpg.program` found, a commit without them that doesn't run the hook, and one with them that does. For part 4
they cover parsing branches (upstreams, `gone`, a remote's HEAD left out), the log (refs, a separator in a subject),
`diff-tree` output (renames, spaces) and blame (repeated commits, lines not committed); branch names git refuses;
and, in real repositories, the log and its paging, a commit's files, text at a commit, blame of unsaved text, a new
branch with and without its `post-checkout` hook, and push (with `-u`), fetch, pull and checking out a remote
branch against a bare remote. What each operation would run: a credential helper and `core.sshCommand` for push
(not skippable) but not for commit, merge drivers only for pull, and `hook.*` never skippable.

The unit tests in `tests/symbol_tests.cpp` cover the symbols of a C++ file (kinds, containers, lines, where the
name starts), searching them (exact first, then prefixes, classes only, `Outer::name`), building from files (only
languages with an outline, unchanged files kept, a changed one read again, stopping early), and the session keeping
recent locations and the git answers (an answer saved before there could be several still loads).

The unit tests in `tests/terminal_tests.cpp` cover the screen (text, 256 and 24-bit colors, the title, scrollback
and its limit, the alternate screen, wide characters, resizing), keys to bytes (application cursor keys, bracketed
paste, Ctrl+C, a cursor position query), link finding (GCC, MSVC, web addresses, `ls -l`, things that aren't
files), and a real pty: a program sees a terminal and `TERM`, starts in its folder, reads typed input, and its exit
code shows; closing a tab ends a shell that ignores SIGINT; a missing shell says so.

## Findings

1. **libvterm's release tarball builds without its Makefile.** The repository needs Perl to generate the encoding
   tables; the 0.3.3 tarball has them, so CodeMan compiles its nine C files directly.
2. **RmlUi sends Enter as text too.** After the Enter key, RmlUi sends a text event with `"\n"`. The terminal has sent
   the key already, so it drops that text. Ctrl and Alt keys come with no text in SDL, so nothing else is dropped.
3. **A bold face by weight isn't safe.** Drawing with the face the font engine gave for the code font's family at weight
   700 showed garbled glyphs (the cause isn't known yet). Bold is drawn as the bright color in the regular face for now.
4. **Status mustn't write.** Git's documentation says `git status` may refresh and write `.git/index` in the
   background; the file watcher would report that and status would be read again. `--no-optional-locks` keeps it
   from writing. (Not seen happen here; it's why the option is there.)
5. **Read config the way git does.** git takes an unquoted `;` in a value as the start of a comment, so
   `clean = git-lfs clean -- %f; touch x` is just LFS's command to git, while a quoted one keeps the rest. A
   home-made parser disagrees with git in cases like this, which is why git reads the config for the check.
6. **Writing the index runs a hook.** `git add` runs the repository's `post-index-change` hook, which is easy to
   miss when thinking of hooks as commit-time only. Stage and unstage turn hooks off.
7. **A flex row draws only elements.** Text placed straight in an RmlUi flex container (`display: flex`) isn't drawn;
   the commit details' author and date lines were empty until their text went in spans.
8. **A new session is already a process group.** `POSIX_SPAWN_SETSID` makes the child a session and process group
   leader, and asking for `POSIX_SPAWN_SETPGROUP` too makes the spawn fail, so a git started in its own session isn't
   given both.
9. **git won't pull divergent branches on its own.** Without `pull.rebase` or `pull.ff` in the user's config, recent
   git refuses to pull when both sides have new commits and says how to choose. CodeMan shows that and leaves the
   choice to the user's config rather than picking one.
10. **Hooks can live in config.** `hook.<name>.command` runs whatever `core.hooksPath` says, so those can't be turned
    off for a "Without Them" and are asked about with Run Them only.
11. **An outline isn't a symbol table.** `int x, y;` is one item holding another, so going by nesting alone made
    `y` a member of `x`. Containers are only the types and namespaces around a symbol.
12. **clangd answers workspace/symbol for the whole include graph.** "Point" brought back 100 symbols, most from the
    system's headers, so its answers are kept to the project's files, as IntelliJ does by default.
13. **Not tried here:** ConPTY (Windows) and `proc_pidinfo` (macOS). They're written to their documentation and
   compile only there.
