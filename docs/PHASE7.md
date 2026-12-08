# Phase 7: Java and Kotlin (M2)

Status: **done**. Parts 1 to 6 are done.

The goal is M2: a Java or Kotlin developer with a Gradle or Maven project gets what a C++ developer got in M1. Code
intelligence comes from the languages' own servers (JDT LS, kotlin-lsp), debugging from java-debug, and the build
from the project's own Gradle or Maven.

- **Part 1: Java editing and JDKs.** tree-sitter-java and a `java` pack (highlighting, folding, indentation,
  Structure, Go to Class); the JDKs on the machine, and the project's JDK.
- **Part 2: JDT LS.** The Java language server, downloaded at a pinned version and run on a JDK that can run it;
  diagnostics, completion and navigation; Maven and Gradle projects imported through it, once the project is
  trusted (importing runs the build's scripts).
- **Part 3: Gradle and Maven.** The project model: which build it is, its wrapper, its modules; tool windows listing
  Gradle tasks and Maven goals, run with problem matchers that make compiler errors clickable.
- **Part 4: Running, testing and debugging Java.** Run configurations for main classes, JUnit tests through the
  build, and debugging through java-debug in JDT LS.
- **Part 5: Kotlin.** tree-sitter-kotlin and a `kotlin` pack, and kotlin-lsp (alpha) with pull diagnostics.
- **Part 6: Mixed projects.** Java and Kotlin in one Gradle project, running and debugging Kotlin (java-debug), and
  what M2 needs that the parts before missed.

## Java editing and JDKs (part 1)

![A Java file](phase7/java.png)

- **The grammar.** tree-sitter-java 0.23.5 (MIT), built in like the C++ and CMake grammars, from its release tag.
  It has no external scanner, so it's one C file.
- **The `java` pack** (`extensions/java/`) gives `.java` files:
  - Highlighting, from tree-sitter-java's own query with more: parameters, fields, enum constants, packages and
    imports, annotations (scoped ones too), records and compact constructors, ALL_CAPS constants, binary literals,
    and operators. A type is told from a variable by its capital first letter only where the grammar can't say
    (`Collections.sort`), so `URL.parse` stays a variable.
  - Folding of class, interface, enum, record and annotation bodies, blocks, switch blocks, array initializers,
    argument and parameter lists, and block comments.
  - Indentation from the tree, as for C++: Enter in a block goes one in, a closing brace comes back, a `case`'s
    statements go one in from it, and Code > Auto-Indent fixes every line.
  - Structure: classes, records, interfaces, annotation types, enums with their constants, methods,
    constructors and fields, nested. The same outline feeds the project's symbols, so Go to Class and Go to Symbol
    find Java too.
  - A file icon of its own, in the danger color, as Java's is usually red.
- **The JDKs** (`src/project/Jdks.cpp`) are found where they're usually installed: `JAVA_HOME`, the `java` on PATH
  (through its links), the system's JVM folders (`/usr/lib/jvm`, `/usr/java`, `/opt`;
  `/Library/Java/JavaVirtualMachines` and Homebrew on macOS; `C:/Program Files/<vendor>` on Windows), and SDKMAN!,
  IntelliJ's downloads (`~/.jdks`), Gradle's toolchains (`~/.gradle/jdks`), asdf and mise. A JDK is a folder with
  `bin/java`; its version and vendor come from its `release` file, so nothing is run to find them. One that has no
  `javac` is a runtime: it can run programs and language servers, but not compile. Each is listed once by its real
  folder (so `/usr/lib/jvm/default-java` isn't a second one), newest first.
- **The project's JDK** is the one chosen in File > Project JDK… (or by clicking the status bar's JDK), kept with
  the project's session in CodeMan's data folder. Unchosen, it's JAVA_HOME's if that's a full JDK, else the newest
  full JDK, else the newest runtime. With a Java file open, the status bar says which ("JDK 21", "JRE 25" for a
  runtime, "No JDK"). The popup lists each JDK with its vendor and version, JDK or runtime, where it was found and
  its folder, and Let CodeMan Pick goes back to choosing by itself.

## JDT LS (part 2)

![JDT LS in a Java file](phase7/jdtls.png)

- **The server** is Eclipse JDT LS, as the plan decided, at 1.59.0: the build inside Red Hat's VS Code Java extension
  (EPL), fetched from Open VSX as one archive for every platform (`"any"` in a pack's download) and checked against
  its SHA-256 like clangd. CodeMan downloads it only when asked (click JDT LS in the status bar), or
  `lsp.jdtls.path` names an Eclipse JDT LS launcher jar the user already has.
- **Servers that run on Java.** A pack can now say a server is a jar that runs on Java `N` or newer (`"java": 21`).
  Its command's `{java}` is then the project's JDK if it's new enough, else the newest JDK that is (or the user's
  `lsp.jdtls.java`); without one, the server says it needs Java 21 and File > Project JDK… shows what was found. The
  command can also use `{program}` (the jar), `{data}` (the server's own folder in CodeMan's data folder, never the
  project), `{root}`, and per-platform values the pack gives (`"vars"`: JDT LS's config folder is `config_linux_arm`
  on Linux on ARM). A path with `..` in it is tidied (`{program}/../../config_linux` is the server folder's
  `config_linux`).
- **How it starts.** JDT LS reads its installed configuration as a shared, read-only area and keeps its own state in
  `{data}/config` and `{data}/workspace`, per project, as VS Code does: the install folder is never written, and
  two projects don't share a workspace. Its settings go both in `initializationOptions` and as answers to
  `workspace/configuration`.
- **The JDKs it compiles against.** `java.configuration.runtimes` lists every JDK found, by Java SE name
  (`JavaSE-1.8`, `JavaSE-21`), with the project's JDK as the default, so a build that asks for Java 17 is compiled
  against a 17 when there is one.
- **Trust.** Importing a Gradle or Maven build runs the build's scripts (`build.gradle` is a program), and an
  Eclipse project's own files (`.project`, `.classpath`, `.factorypath`) can switch on annotation processors from
  jars in the project, which JDT LS would run as it compiles. So until the project is trusted, JDT LS runs as its
  syntax-only server (`-Dsyntaxserver=true`, with its syntax-server configuration): it reads no classpath, imports
  nothing and builds nothing. Java files still get syntax errors, Structure, folding and the rest of what the tree
  gives, but not type errors or navigation between files. A pack says what differs while untrusted:
  `"untrustedArgs"`, `"untrustedVars"` and `"untrustedSettings"` (JDT LS also turns Gradle and Maven import, the
  wrapper and autobuild off there). The syntax server keeps its state in a folder of its own. Opening an untrusted
  project with any of those files says so, with Trust Project; File > Trust Project (or CMake's Trust) trusts it,
  and a server that differs untrusted starts again as the full one.
- **Source folders without a build.** Without an imported build, JDT LS would take each file's own folder as a
  source folder, and report every `package` line as wrong. CodeMan works the source folders out from the package
  each `.java` file declares (`src/main/java` for `src/main/java/com/x/A.java` in `com.x`) and gives them as
  `java.project.sourcePaths`; an imported build's own folders take over once it's trusted.
- **Settings that say what runs** (`lsp.<id>.path`, `.java`, `.args`) start the server again when they change.

## Gradle and Maven (part 3)

![The Gradle window](phase7/gradle.png)

- **The build** (`src/project/JavaProject.cpp`) is read from its files, without running it: Gradle if there's a
  `settings.gradle(.kts)` or `build.gradle(.kts)` (Gradle wins when both are there), else Maven if there's a
  `pom.xml`. Its wrapper (`gradlew`, `mvnw`; `.bat`/`.cmd` on Windows), its modules (Gradle's `include(...)` and
  `include '...'`, with `project(':x').projectDir` moving one; Maven's `<modules>`), and the Java release it asks
  for (Maven's `maven.compiler.release`, `.source`, `.target` or `java.version`, following one property; Gradle's
  toolchain `JavaLanguageVersion.of(N)`, `jvmToolchain(N)` or `sourceCompatibility`). Comments are skipped.
- **The Gradle or Maven window** (on the right; View > Gradle or Maven) is named for the build. Gradle's lists the
  tasks `gradle tasks --all` reports, by group; Maven's lists the lifecycle (clean, validate, compile, test,
  package, verify, install). A build with modules has them in the header: the build's own name for the whole
  build, then each module, whose tasks are listed without their prefix and run as `:module:task` (Maven: `-pl
  module -am`). A double click or Enter runs one; Reload reads the files and the tasks again.
- **Running** goes through the Build window, as a CMake build does: the output streams in, and compiler messages
  become problems you can click. javac's (`File.java:12: error: ...`) already matched; now Maven's compiler plugin's
  (`[ERROR] /x/A.java:[12,5] ...`) and Kotlin's, through Gradle (`e: file:///x/A.kt:12:5 ...`, and the older
  `e: /x/A.kt: (12, 5): ...`) and Maven, do too. Gradle runs with `--console=plain`, Maven with `-B -ntp` (no
  prompts, no download progress). Build, Rebuild and Clean in a Java project that isn't also a CMake project run
  `build` (Gradle) or `package` (Maven), with `clean` first or alone.
- **Which Gradle or Maven.** The project's wrapper, else `gradle.path` or `maven.path` from the user's own settings,
  else `gradle` or `mvn` on PATH. `JAVA_HOME` is the project's JDK if it's a full JDK new enough for the release the
  build asks for, else the newest full JDK that is.
- **Trust.** Running Gradle or Maven runs the build's scripts (and a wrapper downloads whatever distribution it
  names), so none of it happens before the project is trusted: the window shows the usual tasks or the lifecycle,
  with Trust Project, and running one says so. Listing Gradle's tasks runs Gradle too, so it waits for trust.
- **Small things.** A tool window can be renamed (`setTitle`); the status bar's message stays on one line.

## Running, testing and debugging Java (part 4)

![Debugging Java](phase7/java-debug.png)

- **java-debug** (Microsoft's, EPL) is a JDT LS plugin: loaded into it, it lists main classes, works out a
  program's classpath and java, compiles, and starts debug sessions. The java pack names it (0.53.2, from the VS
  Code Java Debugger 0.60.0 on Open VSX, at a pinned SHA-256) as one of JDT LS's `"bundles"`: downloading JDT LS
  downloads it too, and once it's installed JDT LS starts with it (`initializationOptions.bundles`).
  `lsp.jdtls.bundles` in the user's settings adds jars of one's own. Untrusted, JDT LS runs as the syntax server,
  which takes no plugins.
- **Run configurations for main classes.** Once JDT LS is ready, again when it finishes importing, and after a
  `.java` file is saved, CodeMan asks it for the project's main classes (`vscode.java.resolveMainClass`): each gets
  a run configuration named for its class ("Greeter"), kept like a CMake target's (generated ones go when their
  class does; edited ones are the user's). They take arguments, a working folder (the project's by default) and
  environment variables like any other.
- **Run** asks JDT LS to compile (`vscode.java.buildWorkspace`; compile errors stop it, and they're in Problems),
  then for the classpath and module path (`resolveClasspath`) and the java for the project's JDK
  (`resolveJavaExecutable`, else the project's JDK), and runs `java -cp … demo.Greeter args` in the Run window.
- **Debug** does the same, then asks java-debug to start a session (`vscode.java.startDebugSession`), which
  listens on a port on this machine. The debug client can now speak DAP over a TCP connection as well as over a
  child's stdio (`src/core/Socket.cpp`). The launch request gives the main class, project, classpath, java,
  arguments, folder and environment, with the program's output in the Debug console. Everything else is the C++
  debugger's: breakpoints, stepping, frames, variables, watches, Run to Cursor.
- **JUnit tests** run through the build: Run All Tests in a Gradle or Maven project runs `test`, and the JUnit XML
  reports it writes (`build/test-results`, `target/surefire-reports`, `target/failsafe-reports`, in modules too)
  fill the Tests window, by class, with each failure's message, stack trace and output. Only reports written by
  that run are read. Rerun Failed Tests runs just those (`--tests demo.GreeterTest.greetsTwo` for Gradle,
  `-Dtest=demo.GreeterTest#greetsTwo` for Maven).

![JUnit results](phase7/junit.png)

## Kotlin (part 5)

![A Kotlin file](phase7/kotlin.png)

- **The grammar** is fwcd's tree-sitter-kotlin 0.3.8 (MIT), the one the plan named, built in with its external
  scanner. tree-sitter-grammars' 1.1.0 was tried first and dropped: it can't parse an annotation on the line before a
  class (`@Suppress("x")` then `data class ...`), which Kotlin code does everywhere.
- **The `kotlin` pack** (`extensions/kotlin/`) gives `.kt` and `.kts` files (so Gradle's Kotlin DSL too):
  - Highlighting from the grammar's own query (nvim-treesitter's, Apache-2.0), with three fixes: a package's name
    is a namespace without its keyword taken in, a function's name is found after modifiers (`override fun`), and
    `package`, `companion`, `by` and `where` are keywords.
  - Folding of class and enum bodies, function bodies, lambdas, `when`, control-structure bodies, argument and
    parameter lists, comments and the import list; indentation from the tree; and Structure: classes, interfaces,
    objects and companions, type aliases, functions and secondary constructors, properties of a class or file (not
    a function's locals), constructor properties (`val x`) and enum entries. Go to Class and Go to Symbol find them.
  - A file icon of its own.
- **kotlin-lsp**, JetBrains' Kotlin language server (alpha, build 271.3588.0), from the "Kotlin by JetBrains" VS Code
  extension for each platform (about 370 MB, with its own Java runtime), downloaded when asked at a pinned SHA-256,
  or `kotlin-lsp` on PATH (Homebrew's), or `lsp.kotlin-lsp.path`. It runs `intellij-server --stdio`.
- **Pull diagnostics.** kotlin-lsp doesn't publish diagnostics; the client asks for them
  (`textDocument/diagnostic`). The LSP client now does, for any server that has `diagnosticProvider`: after a file
  opens, after each batch of changes is sent, and when the server asks for a refresh
  (`workspace/diagnostic/refresh`). One request per file is out at a time; asked again meanwhile, it asks once more
  when that's answered. A result id is kept, so an unchanged file's diagnostics aren't sent again, and a request the
  server cancels for a newer one is retried.
- **Its folders.** An IntelliJ-based server keeps its configuration, caches and indexes in the user's JetBrains
  folders. A pack can now give a server environment variables (`"environment"`, with the command's `{...}` values);
  kotlin-lsp's point `XDG_CACHE_HOME`, `XDG_CONFIG_HOME` and `XDG_DATA_HOME` at its folder in CodeMan's data folder,
  which on Linux keeps everything there (checked: nothing in `~/.config/JetBrains`, `~/.cache/JetBrains` or
  `~/.gradle`). `JAVA_HOME` is the project's JDK (`{jdk}`), for the Gradle it runs. On macOS and Windows IntelliJ
  doesn't follow the XDG folders, so there it keeps them in its usual places (not checked here).
- **Trust.** kotlin-lsp reads a project by running its Gradle build, and has no setting to stop that, so it doesn't
  start until the project is trusted (`"requiresTrust"` in a pack): Kotlin files have the tree's highlighting and
  structure until then. Trusting the project starts it; untrusting it stops it.
- **What it reads.** kotlin-lsp works on Gradle projects (JVM): in a folder without a build it gave no diagnostics
  at all, so Kotlin needs a `build.gradle.kts` (or `.gradle`) to get them.

![kotlin-lsp's diagnostics](phase7/kotlin-lsp.png)

## Mixed projects, and running Kotlin (part 6)

![Debugging Kotlin called from Java](phase7/kotlin-debug.png)

- **Kotlin main functions are run configurations.** A top-level `fun main()` (or `main(args: Array<String>)`,
  `vararg`, `suspend`) in a `.kt` file gets one named for the class it compiles into: `demo.MainKt` for
  `demo/Main.kt` ("MainKt"), or its `@file:JvmName`. They're found from the symbol index (a top-level function named
  `main`), then the file's text, so they're there before any server starts, and again after a `.kt` file is saved. A
  `main` inside an `object` (`@JvmStatic`) isn't found yet.
- **kotlin-lsp runs and debugs them.** kotlin-lsp has a JVM debugger of its own, IntelliJ's (`dap-jvm`), the one
  its VS Code extension uses: `start_debug_server` gives a port, and a DAP `launch` with the main class builds its
  module with the project's Gradle, runs it and debugs it, with breakpoints in Kotlin and Java files alike. The debug
  client connects to it as it does to java-debug (adapter `intellij_jvm`). Run is the same session with `noDebug`:
  the build's and the program's output stream into the Run window, compiler errors in it are clickable, and the exit
  code is the program's. Such a program has no input (its output comes through the debugger).
- **java-debug can't do Kotlin.** Tried first: attached to a JVM running Kotlin, java-debug stops in Java code and
  shows Kotlin frames, but every breakpoint in a `.kt` file is unverified and never hit, as it finds a breakpoint's
  class through JDT's Java model.
- **Java in a project with Kotlin runs through kotlin-lsp too.** JDT LS compiles Java on its own and can't compile
  Java that uses Kotlin classes, so once a project has `.kt` sources every JVM configuration (JDT LS's Java mains
  too) runs and debugs through kotlin-lsp, which builds with Gradle.
- **kotlin-lsp starts when it's needed.** Running a Kotlin program starts kotlin-lsp if no Kotlin file is open,
  and waits for it to finish reading the build; if it's missing, untrusted or turned off, Run says so.
- **JDT LS sees Kotlin's classes.** kotlin-lsp has nothing for Java files (no diagnostics, completion or
  navigation, tried), so Java files stay with JDT LS, which imports a Gradle build through Buildship's Eclipse model,
  where Kotlin's output isn't: every use of a Kotlin class in Java was "cannot be resolved". CodeMan now gives JDT
  LS's import an init script (`--init-script`, through `java.import.gradle.arguments`) that adds each source set's
  `build/classes/kotlin/<set>` to the Eclipse classpath of projects with the Kotlin JVM plugin. Java code then
  resolves Kotlin classes, with completion, once they've been compiled (a build, or a Run). Go to Declaration on one
  finds nothing yet: JDT LS sees only the class file.
- **Servers hear of files changed on disk.** CodeMan never sent `workspace/didChangeWatchedFiles`, so a file made
  outside the editor (by a build, git, a terminal, or the self-test) was unknown to every server until it restarted:
  kotlin-lsp couldn't place a breakpoint in a new `.kt` file. Servers' watchers (`client/registerCapability`, LSP
  globs, relative patterns too, and which kinds of change) are now kept, files created or deleted are found by
  comparing the project's file list before and after each rescan the file watcher starts, and a saved file counts as
  changed (so JDT LS hears of a saved `build.gradle`, which it never opens). Each server is told only of what it
  watches. A file changed outside the editor, but not created or deleted, isn't reported yet.
- **The Gradle JDT LS imports with.** A build without a wrapper imports with the Gradle in `gradle.path`, when set
  (`java.import.gradle.home`), the same one the Gradle window runs, rather than one Buildship downloads.

## Self-test (268 of 268 pass)

The Phase 6 checks pass. With everything present (JDT LS, java-debug, a real Gradle and kotlin-lsp) all 268 run;
without them, the checks that need them are skipped and say so.

These are new in part 6, with kotlin-lsp and a real Gradle, on a Gradle build with Kotlin in `kotlin/src/main/kotlin`
and Java in `kotlin/src/main/java` (Kotlin's `main` calls Java's `Hello`, which calls Kotlin's `Shout`):

- `Main.kt`'s `fun main(args: Array<String>)` is the run configuration "MainKt" (`demo.MainKt`).
- Run builds it with Gradle through kotlin-lsp and runs it with two arguments: it prints `Hello, Kotlin! A, B`, exit
  code 0.
- Debug stops at a breakpoint in `Main.kt`; resumed, at one in `Shout.kt`, whose caller's frame is in `Hello.java`
  and its caller's in `Main.kt`, with variables; with both breakpoints taken away while paused, Resume runs it to
  its end.
- With JDT LS too, it imports the build (with `gradle.path`'s Gradle and the init script) and reports only the error
  put in `Hello.java`, not `Shout` (a Kotlin class) as unresolved.

These are new in part 5:

- A `.kt` file is Kotlin: its package keyword, class name, function name, string and built-in type are highlighted
  from the tree, and Structure lists its class, property, method and function.

With kotlin-lsp (`CODEMAN_TEST_KOTLIN_LSP`: its `intellij-server`), the project given a Kotlin `build.gradle.kts`:

- Untrusted, kotlin-lsp waits, and there are no diagnostics.
- Trusted, it starts, reads the Gradle project, and its pulled diagnostics show `val count: String = 42`'s type
  mismatch.

These are new in part 4. With JDT LS (see part 2) and java-debug
(`CODEMAN_TEST_JAVA_DEBUG`: its plugin jar):

- JDT LS with java-debug finds `demo.Greeter`'s main method, and it becomes the run configuration "Greeter".
- Run compiles it in JDT LS and runs it on its classpath with two arguments: it prints `Hello, World, Moon`.
- Debug stops at a breakpoint in `toString`, at line 16, with its frames and variables; Resume runs it to its end,
  with its output in the console.

With the stand-in `gradlew`:

- Run All Tests runs `test` and reads its JUnit report into the Tests window: one passed, one failed with its
  message and stack trace.
- Rerun Failed runs `test --tests demo.GreeterTest.greetsTwo`.

With a real Gradle (`CODEMAN_TEST_GRADLE`: its program; checked with Gradle 9.9.3 on JetBrains Runtime 25, with
`GRADLE_USER_HOME` in a scratch folder), on a `build.gradle.kts` with JUnit 5 from Maven Central:

- Its tasks are listed by group: `build` in Build tasks, `test` in Verification tasks, `compileJava` in Other tasks.
- Run All Tests runs the tests; one passes and one fails, the failure's message read from Gradle's own report and
  the test's class found in the project.
- Rerun Failed runs only the failed one.

These are new in part 3, with stand-ins for `gradlew` and `mvnw` (shell scripts that print
what the real ones would), so they need no network and no build; they don't run on Windows:

- A Gradle build is found with its wrapper, its module and the Java release its module's build file asks for, and
  its tasks are listed by group.
- Running `build` shows its output in the Build window and makes javac's error a problem (file and line), with
  `JAVA_HOME` set to a JDK for that release.
- A module's view lists its own tasks, and a task run there is `:app:test`.
- A Maven build lists its lifecycle, in a window named Maven; `package` runs in batch mode, and the compiler
  plugin's error is a problem with its column.

These are new in part 2:

- The Java pack names JDT LS, to run on Java 21 or newer, with a pinned download for this platform.

These run when there's a JDT LS to run (a download, or `CODEMAN_TEST_JDTLS` set to a launcher jar) and a Java 21:

- Untrusted, JDT LS runs as its syntax-only server (its flag, its configuration, its own workspace) and reports no
  type errors.

- JDT LS starts on a Java 21 or newer, with its workspace in CodeMan's data folder and its shared configuration
  beside the jar.
- A `String s = 42;` is reported as a type mismatch, and nothing else: the package is right, as its source folder
  came from the package line.
- Go to Declaration on `Greeter(` goes to `Greeter.java`.

These are new in part 1:

- A `.java` file opens as Java, and its package keyword, class name, constant, method name, string and annotation
  are highlighted as such, from the tree.
- Structure lists the class, its two fields, its constructor and its two methods.
- Go to Class finds the Java class.
- The status bar names the project's JDK for a Java file ("No JDK" on a machine without one).
- Project JDK lists the JDKs found with the project's marked, and choosing another makes it the project's.

The unit tests cover the Java pack (every query compiles; highlighting of keywords, comments, annotations, types,
constants, fields, methods, parameters and numbers; the outline, nested; folds), Java indentation (Enter in a class
and a method, auto-indent of if/else and switch), Java version strings (`1.8.0_402` is 8), reading a JDK (vendor,
version, JDK or runtime, no release file), and finding them: newest first, a full JDK before a runtime of the same
release, a link to one already found, a macOS bundle, and which is picked (JAVA_HOME's, unless too old; a chosen
one; none new enough). For part 2 they cover a Java file's package (past comments and annotations, spaced, unfinished) and a
project's source folders (Maven's main and test, a file whose folder doesn't match its package, the default package,
files that aren't Java), and what marks a build JDT LS would read (Eclipse's project files too). For part 3
they cover Gradle's settings (both include forms, a moved project, comments and includeBuild left out), Maven's
modules, the Java release from each kind of file, Gradle's task list (groups, descriptions, a task with none, the
lines around it), detecting each build and its wrapper, the commands (a module, batch mode), and javac, Maven and
Kotlin messages. For part 4 they cover JUnit reports (Gradle's and Surefire's, passed, failed, errors, skipped,
entities and CDATA, the output), where reports are found (modules, not `src`), test filters, and DAP over a TCP
port (initialize, an event, disconnect, nothing listening). For part 5 they cover the Kotlin pack (every query compiles; highlighting of
keywords, comments, annotations, types, built-in types, functions after modifiers, enum entries, strings, numbers
and parameters; the outline, nested; folds), Kotlin indentation, and pull diagnostics against the stand-in server
in pull mode (switched on by an environment variable given through the client, so that's checked too): a first
pull, an unchanged one that sends nothing, a changed one, and the server's refresh request. For part 6 they cover
finding a Kotlin file's main class (the file facade, `@file:JvmName`, the forms of `main`, and what isn't one), which
files are Kotlin sources, Java and Kotlin run configurations kept apart (and the language kept in the session), LSP
globs, and file changes sent to the stand-in server only as its registered watchers ask.

## Findings

1. **The JDK on PATH may be only a runtime.** Ubuntu's `openjdk-25-jre` puts `java` on PATH with a `release` file
   that lists `jdk.compiler` among its modules, but there's no `javac`. Looking for `bin/javac` is the only check that
   holds.
2. **Later patterns win.** As in the C++ pack, a node captured by two patterns gets the later one's color, so the
   ALL_CAPS constant pattern has to come after the field one, or `static final int LIMIT` is colored as a field.
3. **JDT LS guesses a lone file's source folder from where it is.** Without an imported build it took
   `src/main/java/demo` as the source folder for a file in package `demo`, so every file had a package error; the
   source folders have to be given.
4. **JDT LS writes into its `-configuration` folder.** VS Code's Java extension gives it the installed one as a
   read-only shared area and a configuration folder per workspace for that reason; CodeMan does the same, so the
   install folder isn't written (not checked here by running it on the installed folder).
5. **Gson sends java-debug's build status as a number.** `vscode.java.buildWorkspace` answers with
   `BuildWorkspaceStatus` (FAILED, SUCCEED, WITH_ERROR, CANCELLED); CodeMan takes it as an ordinal or a name.
6. **A failed test fails the build.** Gradle and Maven exit with an error when a test fails, which opened the Build
   window over the Tests window; the test results are now read last, so they're what shows.
7. **Gradle starts a failure's message with the exception's class** (`org.opentest4j.AssertionFailedError:
   expected ...`); the stand-in's report didn't. The class is taken off, as the stack trace says it, and the Tests
   window keeps a test's name whole and cuts the message instead.
8. **kotlin-lsp needs a Gradle project.** In a plain folder it answered every diagnostic request with nothing; with
   a `build.gradle.kts` (the Kotlin JVM plugin) it ran Gradle and reported both errors after about 55 seconds on a
   first start, the Kotlin plugin downloaded once.
9. **IntelliJ's folders follow XDG on Linux.** `IJ_JAVA_OPTIONS` with `idea.config.path` and the rest moved its
   logs, but not its per-workspace indexes; the XDG variables moved everything. They also avoid putting a path
   in an options string that's split on spaces (macOS's Application Support has one).
10. **A long status message pushed the status bar apart.** Everything else in it now keeps its size, and only the
    message is cut.
11. **java-debug can't place breakpoints in Kotlin.** Attached to a JVM running Kotlin, it stops in Java and shows
    Kotlin frames, but breakpoints in `.kt` files stay unverified and are never hit. kotlin-lsp's own debugger
    (IntelliJ's) does both languages, so Kotlin and mixed projects debug through it.
12. **kotlin-lsp has nothing for Java files.** In a mixed project it gave no diagnostics, completion, hover or
    navigation in a `.java` file, so Java stays with JDT LS, which needed the Kotlin classes on its classpath (the init
    script). JDT LS splits `java.import.gradle.arguments` at spaces, quotes or not, so the script's path can't have one. It's
    kept only in CodeMan's data folder (never the shared temporary folder, as Gradle runs it) and rewritten unless it's
    exactly CodeMan's; where that folder's path has a space (macOS's Application Support), it isn't given.
13. **kotlin-lsp's debugger differs from java-debug in small ways.** Frame sources are `file://` URIs though paths
    were asked for, frame names start with "at ", thread ids change at every stop, and `terminated` can come before
    `exited`, so Run waits for the reply to a disconnect before deciding how the program ended.
14. **kotlin-lsp runs through Gradle unless told otherwise.** A launch without `"tool": "java"` (which the VS Code
    extension always adds to an `intellij_jvm` launch) ran the program as Gradle's `ideRun` task, whose output comes
    after the session has said it's terminated, so the Debug console missed it. With it, kotlin-lsp builds with
    Gradle, then runs `java` itself and the output comes first. Found with `CODEMAN_DAP_LOG`: set to a file, every
    DAP message is written there, both ways.
15. **New files were invisible to the servers.** Nothing told a server of a file created outside the editor (see
    part 6); kotlin-lsp couldn't place a breakpoint in a `.kt` file written while it ran.
