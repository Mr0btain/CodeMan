#include "Make.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <regex>
#include <set>

namespace cm {

namespace fs = std::filesystem;

namespace {

bool isFile(const fs::path& path)
{
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

std::string lower(std::string text)
{
    for (char& c : text)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

/** The program's name without its folder or .exe */
std::string programName(const std::string& word)
{
    std::string name = fs::path(word).filename().string();
    if (name.size() > 4 && lower(name.substr(name.size() - 4)) == ".exe")
        name.resize(name.size() - 4);
    return name;
}

bool isCompiler(const std::string& word)
{
    static const std::regex compiler(R"(^([A-Za-z0-9_.+]+-)*(gcc|g\+\+|cc|c\+\+|clang|clang\+\+|icc|icpc|icx|icpx)(-[0-9][0-9.]*)?$)");
    return std::regex_match(programName(word), compiler);
}

bool isArchiver(const std::string& word)
{
    static const std::regex archiver(R"(^([A-Za-z0-9_.+]+-)*(ar|gcc-ar|llvm-ar)(-[0-9][0-9.]*)?$)");
    return std::regex_match(programName(word), archiver);
}

/** Programs that run the compiler after them */
bool isWrapper(const std::string& word)
{
    static const std::set<std::string> wrappers = {"ccache", "sccache", "distcc", "icecc", "time", "nice", "env"};
    return wrappers.count(programName(word)) > 0;
}

bool isSource(const std::string& word)
{
    static const std::set<std::string> extensions = {".c", ".cc", ".cpp", ".cxx", ".c++", ".cp", ".m", ".mm", ".C", ".CPP"};
    const std::string extension = fs::path(word).extension().string();
    return extensions.count(extension) > 0;
}

/** Options whose value is the next word */
bool takesValue(const std::string& option)
{
    static const std::set<std::string> options = {
        "-o",        "-I",       "-D",          "-U",         "-include",  "-imacros", "-isystem",  "-iquote",
        "-idirafter", "-iprefix", "-iwithprefix", "-isysroot", "-x",        "-MF",      "-MT",       "-MQ",
        "-arch",     "-target",  "-Xlinker",    "-Xclang",    "-Xpreprocessor", "-Xassembler", "-L", "-l",
        "-T",        "-u",       "-z",          "-aux-info",  "--sysroot", "-B",       "-e",        "-specs"};
    return options.count(option) > 0;
}

bool isAssignment(const std::string& word)
{
    const std::size_t eq = word.find('=');
    if (eq == 0 || eq == std::string::npos)
        return false;
    return std::all_of(word.begin(), word.begin() + std::ptrdiff_t(eq),
                       [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

/** "make[1]: Entering directory '/x'" → /x; also with make's old `quote' */
std::optional<std::pair<bool, fs::path>> directoryChange(std::string_view line)
{
    static const std::regex change(R"(^\S*make(\.exe)?(\[\d+\])?: (Entering|Leaving) directory [`'"](.*)['"]\s*$)");
    std::cmatch m;
    if (!std::regex_match(line.data(), line.data() + line.size(), m, change))
        return std::nullopt;
    return std::make_pair(m[3].str() == "Entering", fs::path(m[4].str()));
}

} // namespace

fs::path findMakefile(const fs::path& root)
{
    if (root.empty())
        return {};
    for (const char* name : {"GNUmakefile", "makefile", "Makefile"})
        if (isFile(root / name))
            return root / name;
    return {};
}

bool isMakefileProject(const fs::path& root) { return !isCMakeProject(root) && !findMakefile(root).empty(); }

fs::path findCompileCommands(const fs::path& root)
{
    if (root.empty())
        return {};
    if (isFile(root / "compile_commands.json"))
        return root / "compile_commands.json";
    std::vector<fs::path> folders;
    for (const char* name : {"build", "out", "builddir"})
        folders.push_back(root / name);
    std::vector<fs::path> others;
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        std::error_code typeError;
        if (!name.empty() && name[0] != '.' && it->is_directory(typeError) &&
            std::find(folders.begin(), folders.end(), it->path()) == folders.end())
            others.push_back(it->path());
    }
    std::sort(others.begin(), others.end());
    folders.insert(folders.end(), others.begin(), others.end());
    for (const fs::path& folder : folders)
        if (isFile(folder / "compile_commands.json"))
            return folder / "compile_commands.json";
    return {};
}

std::vector<std::string> makeDatabaseCommand(const std::string& make) { return {make, "-pRrq", ".DEFAULT"}; }

std::vector<std::string> makeDryRunCommand(const std::string& make) { return {make, "-n", "-B", "-k", "-w"}; }

std::vector<std::string> makeBuildCommand(const std::string& make, const std::string& target, BuildAction action,
                                          int jobs)
{
    std::vector<std::string> command = {make, "-j" + std::to_string(std::max(jobs, 1)), "-w"};
    if (action == BuildAction::Clean) {
        command.push_back("clean");
        return command;
    }
    if (action == BuildAction::Rebuild)
        command.push_back("-B");
    if (!target.empty())
        command.push_back(target);
    return command;
}

MakeDatabase parseMakeDatabase(std::string_view output, const fs::path& root, std::string_view makefileText)
{
    MakeDatabase db;
    std::vector<std::string_view> lines;
    for (std::size_t start = 0; start <= output.size();) {
        std::size_t end = output.find('\n', start);
        if (end == std::string_view::npos)
            end = output.size();
        std::string_view line = output.substr(start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lines.push_back(line);
        start = end + 1;
    }
    bool files = false;
    bool notTarget = false;
    std::vector<std::string> candidates;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string_view line = lines[i];
        if (line.rfind("# Make data base", 0) == 0)
            db.ok = true;
        if (line.rfind("MAKEFILE_LIST := ", 0) == 0) {
            db.makefiles.clear();
            for (const std::vector<std::string>& words : splitShellCommands(line.substr(17)))
                for (const std::string& file : words)
                    db.makefiles.push_back((root / file).lexically_normal());
        } else if (line.rfind(".DEFAULT_GOAL := ", 0) == 0) {
            db.defaultGoal = std::string(line.substr(17));
        }
        if (line == "# Files") {
            files = true;
            continue;
        }
        if (line.rfind("# files hash-table stats", 0) == 0 || line == "# VPATH Search Paths") {
            files = false;
            continue;
        }
        if (!files)
            continue;
        if (line == "# Not a target:") {
            notTarget = true;
            continue;
        }
        if (line.empty()) {
            notTarget = false;
            continue;
        }
        if (line[0] == '#' || line[0] == '\t' || line[0] == ' ')
            continue;
        // "name: prerequisites", or "name:: …" for double-colon rules
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0)
            continue;
        const std::string name(line.substr(0, colon));
        if (name == ".PHONY") {
            const std::vector<std::vector<std::string>> words = splitShellCommands(line.substr(colon + 1));
            if (!words.empty())
                db.phony = words.front();
        }
        if (!notTarget)
            candidates.push_back(name);
        notTarget = false;
    }
    if (!db.ok)
        return db;

    // Where the Makefile names each target first
    std::map<std::string, std::size_t> order;
    std::size_t lineNumber = 0;
    for (std::size_t start = 0; start < makefileText.size(); ++lineNumber) {
        std::size_t end = makefileText.find('\n', start);
        if (end == std::string_view::npos)
            end = makefileText.size();
        const std::string_view line = makefileText.substr(start, end - start);
        start = end + 1;
        if (line.empty() || line[0] == '\t' || line[0] == '#')
            continue;
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || (colon + 1 < line.size() && line[colon + 1] == '='))
            continue;
        const std::vector<std::vector<std::string>> words = splitShellCommands(line.substr(0, colon));
        if (words.size() == 1)
            for (const std::string& word : words.front())
                order.emplace(word, lineNumber);
    }

    const std::set<std::string> phony(db.phony.begin(), db.phony.end());
    // Files that aren't what you'd build by name. Libraries are, when a link writes them (makeModel)
    static const std::set<std::string> intermediate = {".o", ".obj", ".d", ".h", ".hpp", ".hh", ".mk", ".lo", ".la", ".in"};
    std::vector<std::string> kept;
    for (const std::string& name : candidates) {
        if (name.empty() || name[0] == '.' || name.find_first_of("%$ ") != std::string::npos)
            continue;
        if (!phony.count(name) &&
            (isSource(name) || intermediate.count(fs::path(name).extension().string()) ||
             std::find(db.makefiles.begin(), db.makefiles.end(), (root / name).lexically_normal()) != db.makefiles.end()))
            continue;
        if (std::find(kept.begin(), kept.end(), name) == kept.end())
            kept.push_back(name);
    }
    std::stable_sort(kept.begin(), kept.end(), [&](const std::string& a, const std::string& b) {
        const bool aGoal = a == db.defaultGoal, bGoal = b == db.defaultGoal;
        if (aGoal != bGoal)
            return aGoal;
        const auto ia = order.find(a), ib = order.find(b);
        const std::size_t la = ia == order.end() ? SIZE_MAX : ia->second;
        const std::size_t lb = ib == order.end() ? SIZE_MAX : ib->second;
        return la != lb ? la < lb : a < b;
    });
    db.targets = std::move(kept);
    return db;
}

std::vector<std::vector<std::string>> splitShellCommands(std::string_view line)
{
    std::vector<std::vector<std::string>> commands(1);
    std::string current;
    bool inWord = false;
    bool redirect = false; // the next word is a redirection's file
    char quote = 0;
    auto endWord = [&] {
        if (inWord) {
            if (redirect)
                redirect = false;
            else
                commands.back().push_back(std::move(current));
        }
        current.clear();
        inWord = false;
    };
    auto endCommand = [&] {
        endWord();
        if (!commands.back().empty())
            commands.emplace_back();
    };
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote == '\'') {
            if (c == '\'')
                quote = 0;
            else
                current += c;
        } else if (quote == '"') {
            if (c == '"')
                quote = 0;
            else if (c == '\\' && i + 1 < line.size() && std::string_view("\"\\$`\n").find(line[i + 1]) != std::string_view::npos)
                current += line[++i];
            else
                current += c;
        } else if (c == '\'' || c == '"') {
            quote = c;
            inWord = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            if (line[i + 1] != '\n')
                current += line[i + 1];
            ++i;
            inWord = inWord || line[i] != '\n';
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            endWord();
        } else if (c == ';' || c == '|' || c == '&' || c == '(' || c == ')') {
            // ">&2" is a redirection, not a command in the background
            if (c == '&' && i > 0 && (line[i - 1] == '>' || line[i - 1] == '<'))
                continue;
            endCommand();
            if (i + 1 < line.size() && line[i + 1] == c)
                ++i;
        } else if (c == '>' || c == '<') {
            // "2>" : the digits were the redirection's, not a word
            if (inWord && !current.empty() && std::all_of(current.begin(), current.end(), [](char d) { return std::isdigit(static_cast<unsigned char>(d)); })) {
                current.clear();
                inWord = false;
            }
            endWord();
            if (i + 1 < line.size() && (line[i + 1] == '>' || line[i + 1] == '&'))
                ++i;
            // ">&2" names no file
            if (line[i] == '&') {
                while (i + 1 < line.size() && std::isdigit(static_cast<unsigned char>(line[i + 1])))
                    ++i;
                continue;
            }
            redirect = true;
        } else {
            current += c;
            inWord = true;
        }
    }
    endWord();
    if (commands.back().empty())
        commands.pop_back();
    return commands;
}

MakeDryRun parseMakeDryRun(std::string_view output, const fs::path& root)
{
    MakeDryRun run;
    std::vector<fs::path> dirs = {root};
    std::string pending; // a line continued with a backslash
    auto handle = [&](const std::string& text) {
        if (auto change = directoryChange(text)) {
            if (change->first)
                dirs.push_back(change->second.is_absolute() ? change->second : dirs.back() / change->second);
            else if (dirs.size() > 1)
                dirs.pop_back();
            return;
        }
        if (text.find("*** ") != std::string::npos && text.find("make") != std::string::npos) {
            run.errors.push_back(text);
            return;
        }
        fs::path dir = dirs.back();
        for (std::vector<std::string> words : splitShellCommands(text)) {
            // A cd is for the commands after it on the line, as each recipe line has its own shell
            if (words.size() == 2 && words[0] == "cd") {
                dir = (fs::path(words[1]).is_absolute() ? fs::path(words[1]) : dir / words[1]).lexically_normal();
                continue;
            }
            std::size_t first = 0;
            while (first < words.size() && (isAssignment(words[first]) || isWrapper(words[first])))
                ++first;
            words.erase(words.begin(), words.begin() + std::ptrdiff_t(first));
            if (words.empty())
                continue;
            auto absolute = [&](const std::string& file) {
                return (fs::path(file).is_absolute() ? fs::path(file) : dir / file).lexically_normal();
            };
            if (isArchiver(words[0])) {
                // ar rcs libx.a a.o b.o
                if (words.size() >= 3 && words[1].find_first_of("rq") != std::string::npos)
                    run.outputs.push_back({MakeOutput::Kind::StaticLibrary, absolute(words[2])});
                continue;
            }
            if (!isCompiler(words[0]))
                continue;
            bool compileOnly = false, shared = false, preprocess = false;
            std::string out;
            std::vector<std::size_t> sources;
            std::size_t inputs = 0;
            for (std::size_t i = 1; i < words.size(); ++i) {
                const std::string& w = words[i];
                if (w == "-c" || w == "-S")
                    compileOnly = true;
                else if (w == "-shared" || w == "-dynamiclib")
                    shared = true;
                else if (w == "-E" || w == "-M" || w == "-MM")
                    preprocess = true;
                else if (w == "-o" && i + 1 < words.size())
                    out = words[++i];
                else if (w.rfind("-o", 0) == 0 && w.size() > 2)
                    out = w.substr(2);
                else if (takesValue(w))
                    ++i;
                else if (!w.empty() && w[0] != '-') {
                    ++inputs;
                    if (isSource(w))
                        sources.push_back(i);
                }
            }
            if (preprocess)
                continue;
            for (const std::size_t s : sources) {
                // Each file's entry names only it
                nlohmann::json arguments = nlohmann::json::array();
                for (std::size_t i = 0; i < words.size(); ++i)
                    if (i == s || std::find(sources.begin(), sources.end(), i) == sources.end())
                        arguments.push_back(words[i]);
                run.commands.push_back({{"directory", dir.string()},
                                        {"arguments", std::move(arguments)},
                                        {"file", absolute(words[s]).string()}});
            }
            if (!compileOnly && !out.empty() && inputs > 0)
                run.outputs.push_back({shared ? MakeOutput::Kind::SharedLibrary : MakeOutput::Kind::Executable, absolute(out)});
        }
    };
    for (std::size_t start = 0; start < output.size();) {
        std::size_t end = output.find('\n', start);
        if (end == std::string_view::npos)
            end = output.size();
        std::string line(output.substr(start, end - start));
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty() && line.back() == '\\') {
            line.pop_back();
            pending += line + " ";
            continue;
        }
        handle(pending + line);
        pending.clear();
    }
    if (!pending.empty())
        handle(pending);
    return run;
}

CMakeModel makeModel(const MakeDatabase& database, const MakeDryRun& dryRun, const fs::path& root)
{
    CMakeModel model;
    model.ok = database.ok;
    model.generator = "make";
    // Not the dependency files a build writes and the Makefile includes: they'd load the project again after each build
    for (const fs::path& file : database.makefiles)
        if (file.extension() != ".d")
            model.cmakeFiles.push_back(file);
    const std::set<std::string> phony(database.phony.begin(), database.phony.end());
    for (const std::string& name : database.targets) {
        CMakeTarget target;
        target.name = name;
        target.type = "UTILITY";
        target.folder = root;
        if (!phony.count(name)) {
            const fs::path path = (root / name).lexically_normal();
            for (const MakeOutput& out : dryRun.outputs)
                if (out.path == path) {
                    target.type = out.kind == MakeOutput::Kind::Executable      ? "EXECUTABLE"
                                  : out.kind == MakeOutput::Kind::SharedLibrary ? "SHARED_LIBRARY"
                                                                                : "STATIC_LIBRARY";
                    target.artifacts = {path};
                }
            // A library file nothing writes is only a file
            const std::string extension = path.extension().string();
            if (target.artifacts.empty() &&
                (extension == ".a" || extension == ".so" || extension == ".dylib" || extension == ".dll" || extension == ".lib"))
                continue;
        }
        model.targets.push_back(std::move(target));
    }
    return model;
}

} // namespace cm
