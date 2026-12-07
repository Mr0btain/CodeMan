#include "BuildOutput.hpp"

#include <cctype>
#include <regex>

namespace cm {

namespace fs = std::filesystem;

namespace {

BuildProblem::Severity severityOf(const std::string& word)
{
    if (word == "warning")
        return BuildProblem::Severity::Warning;
    if (word == "note" || word == "remark" || word == "info")
        return BuildProblem::Severity::Note;
    return BuildProblem::Severity::Error;
}

int number(const std::ssub_match& match) { return match.matched ? std::stoi(match.str()) : 0; }

} // namespace

std::string stripAnsi(std::string_view line)
{
    std::string out;
    out.reserve(line.size());
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '[') {
            // CSI: parameters and intermediates up to a final byte in @..~
            i += 2;
            while (i < line.size() && !(line[i] >= '@' && line[i] <= '~'))
                ++i;
            continue;
        }
        out += line[i];
    }
    return out;
}

std::optional<BuildProblem> parseFileReference(std::string_view raw, const fs::path& folder)
{
    const std::string text = stripAnsi(raw);
    // A file name with an extension, then the line: "path:12:" or "path(12):"
    static const std::regex colon(R"(^\s*((?:[A-Za-z]:)?[^\s:()]*\.[A-Za-z0-9+]+):(\d+)(?::(\d+))?:?\s*(.*)$)");
    static const std::regex parens(R"(^\s*((?:[A-Za-z]:)?[^\s:()]*\.[A-Za-z0-9+]+)\((\d+)(?:,(\d+))?\):?\s*(.*)$)");
    std::smatch m;
    if (!std::regex_match(text, m, colon) && !std::regex_match(text, m, parens))
        return std::nullopt;
    BuildProblem p;
    fs::path file(m[1].str());
    if (file.is_relative())
        file = folder / file;
    p.file = file.lexically_normal();
    p.line = number(m[2]);
    p.column = number(m[3]);
    p.message = m[4].str();
    std::string lower = p.message;
    for (char& c : lower)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    const bool bad = lower.find("fail") != std::string::npos || lower.find("error") != std::string::npos ||
                     lower.find("assert") != std::string::npos;
    p.severity = bad ? BuildProblem::Severity::Error : BuildProblem::Severity::Note;
    if (lower.find("warning") != std::string::npos && !bad)
        p.severity = BuildProblem::Severity::Warning;
    return p;
}

BuildOutputParser::BuildOutputParser(fs::path folder) : folder_(std::move(folder)) {}

fs::path BuildOutputParser::resolve(const std::string& file) const
{
    fs::path path(file);
    if (path.is_relative())
        path = (dirs_.empty() ? folder_ : dirs_.back()) / path;
    return path.lexically_normal();
}

std::optional<BuildProblem> BuildOutputParser::line(std::string_view raw)
{
    std::string text = stripAnsi(raw);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n'))
        text.pop_back();

    // make[2]: Entering directory '/home/me/build'
    static const std::regex entering(R"(^\S*make(?:\[\d+\])?: (Entering|Leaving) directory [`'"](.*)['"]$)");
    // src/main.cpp:3:5: error: 'x' was not declared   (GCC, Clang; a drive letter is allowed)
    static const std::regex gcc(R"(^((?:[A-Za-z]:)?[^:]+):(\d+):(?:(\d+):)? *(fatal error|error|warning|note|remark): *(.*)$)");
    // C:\src\main.cpp(3,5): error C2065: 'x': undeclared identifier   (MSVC, with MSBuild's "12>" in front)
    static const std::regex msvc(R"(^\s*(?:\d+>)?(.+?)\((\d+)(?:,(\d+))?\) ?: *(fatal error|error|warning|note) *([A-Z]+\d+)? *: *(.*)$)");
    // main.obj : error LNK2019: unresolved external symbol ...
    static const std::regex msvcTool(R"(^\s*(?:\d+>)?(.+?) : *(fatal error|error|warning) ([A-Z]+\d+) *: *(.*)$)");
    // /usr/bin/ld: main.o: in function `main': ... ; collect2: error: ld returned 1 exit status
    static const std::regex linker(R"(^(?:\S*/)?(?:ld|ld\.lld|ld\.gold|ld64\.lld|lld-link|collect2)(?:\.exe)?: (?:(error|warning): )?(.*)$)");
    // ld: undefined reference: main.cpp:(.text+0x12): undefined reference to `f()'
    static const std::regex undefinedRef(R"(^((?:[A-Za-z]:)?[^:]+):(?:\([^)]*\)|(\d+)): (undefined reference to .*)$)");

    // Maven's compiler: [ERROR] /src/A.java:[12,5] cannot find symbol   (and Kotlin's: [ERROR] /src/A.kt: (12, 5) ...)
    static const std::regex maven(R"(^\[(ERROR|WARNING|INFO)\] +((?:[A-Za-z]:)?[^\[\]]+?\.(?:java|kt|kts|groovy|scala)):? *(?:\[(\d+),(\d+)\]|\((\d+), *(\d+)\)) *(.*)$)");
    // Kotlin through Gradle: e: file:///src/A.kt:12:5 Unresolved reference: x   (older: e: /src/A.kt: (12, 5): ...)
    static const std::regex kotlin(R"(^([ewi]): (?:file://)?((?:/?[A-Za-z]:)?[^:]+?\.kts?):(?:(\d+):(\d+)| \((\d+), (\d+)\):) *(.*)$)");

    std::smatch m;
    if (std::regex_match(text, m, maven)) {
        BuildProblem p;
        p.file = resolve(m[2].str());
        p.line = number(m[3].matched ? m[3] : m[5]);
        p.column = number(m[4].matched ? m[4] : m[6]);
        p.severity = m[1] == "ERROR" ? BuildProblem::Severity::Error : m[1] == "WARNING" ? BuildProblem::Severity::Warning
                                                                                         : BuildProblem::Severity::Note;
        p.message = m[7].str();
        return p;
    }
    if (std::regex_match(text, m, kotlin)) {
        BuildProblem p;
        std::string file = m[2].str();
        // file:///C:/x on Windows
        if (file.size() > 3 && file[0] == '/' && file[2] == ':')
            file.erase(0, 1);
        p.file = resolve(file);
        p.line = number(m[3].matched ? m[3] : m[5]);
        p.column = number(m[4].matched ? m[4] : m[6]);
        p.severity = m[1] == "e" ? BuildProblem::Severity::Error : m[1] == "w" ? BuildProblem::Severity::Warning
                                                                               : BuildProblem::Severity::Note;
        p.message = m[7].str();
        return p;
    }
    if (std::regex_match(text, m, entering)) {
        if (m[1] == "Entering")
            dirs_.emplace_back(m[2].str());
        else if (!dirs_.empty())
            dirs_.pop_back();
        return std::nullopt;
    }
    if (std::regex_match(text, m, gcc)) {
        BuildProblem p;
        p.file = resolve(m[1].str());
        p.line = number(m[2]);
        p.column = number(m[3]);
        p.severity = severityOf(m[4].str());
        p.message = m[5].str();
        return p;
    }
    if (std::regex_match(text, m, msvc)) {
        BuildProblem p;
        p.file = resolve(m[1].str());
        p.line = number(m[2]);
        p.column = number(m[3]);
        p.severity = severityOf(m[4].str());
        p.code = m[5].str();
        p.message = m[6].str();
        return p;
    }
    if (std::regex_match(text, m, undefinedRef)) {
        BuildProblem p;
        p.file = resolve(m[1].str());
        p.line = number(m[2]);
        p.message = m[3].str();
        return p;
    }
    if (std::regex_match(text, m, msvcTool)) {
        BuildProblem p;
        p.severity = severityOf(m[2].str());
        p.code = m[3].str();
        p.message = m[4].str();
        return p;
    }
    if (std::regex_match(text, m, linker)) {
        // "ld: main.o: in function `main':" introduces the error lines after it
        const std::string message = m[2].str();
        if (!m[1].matched && message.find("in function") != std::string::npos)
            return std::nullopt;
        BuildProblem p;
        p.severity = m[1] == "warning" ? BuildProblem::Severity::Warning : BuildProblem::Severity::Error;
        p.message = message;
        return p;
    }
    return std::nullopt;
}

} // namespace cm
