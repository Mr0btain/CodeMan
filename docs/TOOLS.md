# Tools included (between Phase 8's parts 5 and 6)

Status: **in progress**. Part 1 is done.

A user who opens a Java, Kotlin or C++ project shouldn't have to install anything first: not the language server,
not a JDK, not Gradle or Maven. CodeMan gets what it needs: from inside itself in the full installer, or by
downloading it the first time a project needs it in the small one. And a new user who has no project yet gets one
from File > New Project.

Decisions (December 2026):

- **Two installers** (built in Phase 9): a small one that downloads tools on first use, without a click, and a full
  one with clangd, JDT LS, kotlin-lsp, java-debug, CodeLLDB, a JDK, Gradle and Maven inside, for machines that can't
  reach the internet. Both find tools the same way; only where they come from differs.
- **The default JDK is OpenJDK as Eclipse Temurin**, the LTS JDT LS needs (21). Any other is a download away: the
  distributions and versions come from the foojay Disco API, which lists Temurin, Zulu, Corretto, Liberica,
  Microsoft, SapMachine, GraalVM and others. Each project picks its own JDK (that's there since Phase 7).
- **New projects**: C++ with CMake, Java with Gradle or Maven (the user picks), Kotlin with Gradle (kotlin-lsp reads
  only Gradle builds).

## Parts

- **Part 1: Servers without a click.** A server or debug adapter that isn't found downloads when it's first needed
  (`tools.download`: `"automatic"`, the default, `"ask"` or `"never"`), with its progress in the status bar. Tools
  shipped with the app (`<app>/tools/<id>/<version>`, read-only) are used before anything is downloaded, and a
  script fills that folder for the full installer.
- **Part 2: JDKs.** JDKs CodeMan downloaded (`<data>/jdks`) and the bundled one are found like any other. When a
  Java or Kotlin project, or JDT LS, needs a JDK and none will do, Temurin downloads. Project JDK… gains
  "Download a JDK…": a distribution, then a version (LTS first), from the Disco API, checked against the checksum
  it gives.
- **Part 3: Gradle and Maven.** When a build has no wrapper and neither is on the PATH, a pinned Gradle or Maven
  downloads (also bundled in the full installer) and runs it.
- **Part 4: New Project.** File > New Project… and a button on the welcome screen: the language, the build tool
  (for Java), a name, a folder, a package and a JDK. It writes a hello-world project that builds, runs and tests,
  with a Gradle or Maven wrapper, a `.gitignore` and a run configuration, then opens it, trusted.

## Servers without a click (part 1)

- **`tools.download`** (`"automatic"`, the default; `"ask"`; `"never"`) is read from the user's own settings only,
  like every setting that reaches the network or runs a program: a project can't make CodeMan download.
  - `"automatic"`: a language server that isn't found and has a download starts downloading when it's first
    needed, with a message that says so and what it weighs, and its progress where it's always been (the server's
    item in the status bar, which cancels it). Once it's there the server starts. The debugger does the same when
    Debug finds none, then the session starts.
  - `"ask"`: the Phase 3 behaviour, the offer in the message and the status bar.
  - `"never"`: only what's missing and how to install it.
  - One that fails or is cancelled isn't tried again on its own until CodeMan restarts; clicking still does.
- **Tools that come with the app** are in `<app>/tools/<id>/<version>`, beside the executable
  (`Contents/Resources/tools` in a macOS bundle; `CODEMAN_TOOLS` points elsewhere). They're used before a download
  and never written to; only the version the pack pins counts, so an app update that pins a newer one downloads it
  rather than run the old one. A server on the PATH or set in `lsp.<id>.path` still comes first, as before.
- **`cmake/BundleTools.cmake`** fills that folder for the full installer: every pinned download in `extensions/`
  for one platform, checked against its SHA-256 and unpacked as the app unpacks it, through a `.partial` folder.
  `cmake -DOUT=<folder> [-DPLATFORM=linux-x86_64] [-DDOWNLOADS=<cache>] [-DONLY=<ids>] -P cmake/BundleTools.cmake`.
  Phase 9's packaging runs it. For linux-arm64 today it's clangd (no arm64 build: nothing), kotlin-lsp (377 MB),
  JDT LS (54 MB), java-debug (3 MB) and CodeLLDB.

What wasn't done: the full installer itself (Phase 9). Only the java-debug download was tried with the script
against the real server; the others go through the same code. The script's checksum and unpacking were tried by
hand with a local archive (a mismatch leaves nothing behind); the self-test checks the app's side: a server
downloaded on its own, and one used from the app's tools folder without a download.
