# Phase 7: Java and Kotlin (M2)

Status: **in progress**. Part 1 is done.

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
- **Part 5: Kotlin.** tree-sitter-kotlin and a `kotlin` pack, kotlin-lsp (alpha) with pull diagnostics, Gradle's
  Kotlin DSL, and debugging through java-debug.
- **Part 6: Mixed projects.** Java and Kotlin in one Gradle project, and what M2 needs that the parts before missed.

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

## Self-test (238 of 238 pass)

The Phase 6 checks pass. These are new in part 1:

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
one; none new enough).

## Findings

1. **The JDK on PATH may be only a runtime.** Ubuntu's `openjdk-25-jre` puts `java` on PATH with a `release` file
   that lists `jdk.compiler` among its modules, but there's no `javac`. Looking for `bin/javac` is the only check that
   holds.
2. **Later patterns win.** As in the C++ pack, a node captured by two patterns gets the later one's color, so the
   ALL_CAPS constant pattern has to come after the field one, or `static final int LIMIT` is colored as a field.
