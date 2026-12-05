#pragma once

// Reading a build's output a line at a time: compiler and linker messages from GCC, Clang and MSVC become problems
// with a file, a line and a column, so the Build window can make them clickable.
//
// - GCC and Clang: "src/main.cpp:3:5: error: ...", "main.cpp:3: warning: ...", and "note:" lines.
// - MSVC: "C:\src\main.cpp(3,5): error C2065: ...", "main.cpp(3): warning C4100: ...", with MSBuild's "12>" prefix.
// - Linkers: "/usr/bin/ld: main.o: undefined reference ..." and MSVC's "LNK2019" errors, without a file to open.
// - make's "Entering directory" lines change the folder relative paths start from.
// Terminal color codes are taken out first.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct BuildProblem {
    enum class Severity { Error, Warning, Note };
    Severity severity = Severity::Error;
    /** Absolute; empty for a linker error that names no source */
    std::filesystem::path file;
    /** From 1; 0 when the message gives none */
    int line = 0;
    int column = 0;
    std::string message;
    /** The compiler's code: C2065, LNK2019; empty for GCC and Clang */
    std::string code;
};

/**
 * A program's line that starts with a place: "src/a.cpp:12: check failed", "a.cpp:3:7: ...", or "a.cpp(12): ...",
 * as assertions and test frameworks print them. Relative to [folder]. It's an error if the message says it failed,
 * an error or an assertion, otherwise a note. Whether the file exists is the caller's to check
 */
std::optional<BuildProblem> parseFileReference(std::string_view line, const std::filesystem::path& folder);

/** The line with terminal color codes taken out */
std::string stripAnsi(std::string_view line);

class BuildOutputParser {
public:
    /** Relative paths are relative to [folder]: the build folder, where the build tool runs */
    explicit BuildOutputParser(std::filesystem::path folder);
    const std::filesystem::path& folder() const { return folder_; }

    /** Reads one line (without its newline); the problem it reports, if any */
    std::optional<BuildProblem> line(std::string_view line);

private:
    std::filesystem::path resolve(const std::string& file) const;

    std::filesystem::path folder_;
    // make's "Entering directory" stack
    std::vector<std::filesystem::path> dirs_;
};

} // namespace cm
