# Tools included (between Phase 8's parts 5 and 6)

Status: **done**. Parts 1 to 4 are done.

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
  with a Gradle or Maven wrapper and a `.gitignore`, then opens it, trusted (its run configurations are the ones
  CodeMan makes from any project).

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
  (`Contents/Resources/tools` in a macOS bundle, `<prefix>/lib/codeman/tools` when it's in `<prefix>/bin` on Linux, as
  Phase 9's packages are laid out; `CODEMAN_TOOLS` points elsewhere). They're used before a download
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

## JDKs (part 2)

- **Where JDKs come from.** Besides what Phase 7 finds (JAVA_HOME, PATH, the system's folders, SDKMAN!, IntelliJ,
  Gradle, asdf, mise), CodeMan's own: `<data>/jdks`, where it downloads them, and `<app>/tools/jdks`, the full
  installer's. Both show as "CodeMan" in Project JDK….
- **Project JDK… → Download a JDK…** lists the distributions the foojay Disco API knows and still maintains
  (Temurin first: it's the default; then Corretto, GraalVM, Liberica, Microsoft, Oracle OpenJDK, SapMachine, Semeru,
  Zulu, …), then that distribution's versions for this machine, long-term support first, each with its full
  version and size. The one picked downloads (progress in the status bar's JDK item; Project JDK… cancels it) and
  becomes the project's JDK.
- **When there's none.** A Gradle or Maven project with no full JDK new enough for what its build asks, JDT LS
  with no Java 21, or kotlin-lsp with no project JDK (it starts anyway, and restarts once there is one) asks for
  one. `tools.download` decides: `"automatic"` downloads Temurin (21, or newer if more is needed), `"ask"` offers
  it, `"never"` says nothing more. A failed automatic download isn't tried again until CodeMan restarts. Once
  it's there, the servers that waited start.
- **Checking it.** Downloads are https only. The SHA-256 comes from the API, or from the checksum file the API
  points at (Microsoft, SapMachine, GraalVM, Oracle). A build with neither (Corretto's) or only a SHA-1 (Liberica's)
  is refused, and the message says why. tar.gz archives are unpacked with the system's tar (never as their owner),
  zips with miniz; a link that points out of the JDK's folder, or anything that isn't a file, folder or link, fails
  it. It's unpacked in a hidden folder beside the others and only moved in once it holds a bin/java, so a JDK
  half-downloaded is never found.
- **The full installer**: `cmake/BundleTools.cmake` puts Temurin 21 (`-DJDK=<version>`, `OFF` for none) in
  `<OUT>/jdks` the same way.

Tried for real (December 2026, linux-arm64): Temurin 21.0.13.1 and SapMachine 21.0.13.1 (checksum file)
downloaded, unpacked and ran; Liberica was refused for its SHA-1; BundleTools fetched Temurin. The self-test runs
the whole picker against a folder standing in for the API, with a fake JDK, and an automatic download that can't
find what it needs. Not tried: macOS and Windows (the zip path and Contents/Home are unit-tested only).

## Gradle and Maven (part 3)

- **A new kind of pack download, `"buildTools"`**: `{ "id", "name", "download" }`, the download as a server's, with
  an optional `"windowsProgram"` for a launcher that's a script there (`gradle.bat`, `mvn.cmd`). The java pack
  (0.5.0) offers Gradle 9.9.3 and Maven 3.9.16 from their own sites; the SHA-256s pinned were checked against the
  ones Gradle (SHA-256) and Apache (SHA-512) publish. Installed beside the servers (`<data>/servers/gradle/9.9.3`),
  or found in the full installer's tools folder. A pack with build tools takes a restart and is listed with them
  when it's installed, like servers.
- **What runs a build**, in order: the project's wrapper (gradlew, mvnw), then `gradle.path` or `maven.path` from
  the user's settings, then gradle or mvn on the PATH, then the one CodeMan downloaded. JDT LS imports a Gradle build
  with no wrapper with that same Gradle, when there's none on the PATH (it would fetch one of its own otherwise).
- **When there's none**: a trusted project's build with no wrapper and nothing to run it asks, per
  `tools.download`, as servers and JDKs do. The Gradle or Maven window says so, with Download (or Cancel while it
  downloads), and so does running a task. Once it's there, the tasks are listed and JDT LS imports again.

Tried for real: BundleTools put Gradle and Maven in a tools folder, and both ran (`gradle --version`,
`mvn -v` on the Temurin from part 2). The self-test runs a Maven build with no mvnw against a stand-in Maven
download, offered (`"ask"`) and then fetched by itself (`"automatic"`). Not tried: a real Gradle or Maven
download through the app (the same code as servers), or Windows' scripts.

## New Project (part 4)

- **File > New Project…**, and the first button on the welcome screen. The dialog asks for the language (C++, Java,
  Kotlin), the build (CMake; Gradle or Maven; Gradle), a name (it's the folder's: letters, digits, `-`, `_`, `.`),
  where it goes (beside the last project, else `~/CodeManProjects`; typed or picked), and for Java and Kotlin a
  package and a JDK: a full JDK 17 or newer that's found, or Temurin 21 to download. Mistakes show on their field;
  a folder that's there and not empty is refused.
- **What's made** (`src/project/NewProject.cpp`; the versions in `templateVersions`):
  - C++: `CMakeLists.txt` (C++20, compile_commands.json), a `greeting` library, the program, and a CTest test.
  - Java: `App` with `main` and a JUnit 6.1.3 test; Gradle (`build.gradle.kts`, the `application` plugin) or Maven
    (`pom.xml` with `maven.compiler.release`, Surefire 3.6.1).
  - Kotlin: `Main.kt` with `main` and a `kotlin.test` test; Gradle with the Kotlin 2.5.0 plugin.
  - The release they compile for is the chosen JDK's (`sourceCompatibility`, Kotlin's `jvmTarget`), not a toolchain,
    so the build never goes looking for a JDK of its own. A `.gitignore` and a README.
- **Then** it's opened and trusted (CodeMan wrote its build), gets its JDK (or Temurin starts downloading), and its
  main file opens. A Gradle or Maven project then gets its wrapper (Gradle 9.9.3, or Maven 3.9.16 through
  maven-wrapper-plugin 3.3.4), made by running the java pack's pinned Gradle or Maven, downloaded first if need be
  (unless `tools.download` is `"never"`: then whatever's installed), on that JDK. Not the PATH's: a system Gradle
  can be years old (this machine's is 4.4.1) and can't read a Gradle 9 build. It runs in an empty folder holding only
  a settings file, so no build script is read and nothing else is downloaded, and its files are moved in.
- **Nothing around it is read.** Gradle looks upward for a settings file and Maven for a `.mvn` folder, whose
  `jvm.config` it runs the JVM with, so a project made inside someone else's folder could take up theirs. A Gradle
  project has its own `settings.gradle.kts`, and a Maven project its own `.mvn` (empty until the wrapper fills it),
  as does the folder the wrapper is made in. Found by a security review; with a `.mvn/jvm.config` planted one folder
  up, Maven 3.9.16 failed to start in a folder without one, and didn't read it in a folder with one.

Tried for real (December 2026, linux-arm64, Temurin 21): each of the four templates built, ran and passed its test.
C++ with CMake and CTest; Java with Gradle (`gradlew run`, `gradlew test`), Java with Maven (`mvnw package`, its
tests, then `java -cp`), and Kotlin with Gradle, each with its wrapper made as above. The self-test goes through the
dialog (C++ by its Create button, a bad name refused, Java's fields) and makes a Kotlin project whose wrapper comes
from a stand-in Gradle "download". Not tried: Windows and macOS; Java 17 or 25 builds (the templates only set the
release).
