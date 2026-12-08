#include "Debugger.hpp"

#include "core/Process.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace cm {

namespace fs = std::filesystem;

std::string adapterId(DebugAdapter::Kind kind)
{
    switch (kind) {
    case DebugAdapter::Kind::Gdb:
        return "gdb";
    case DebugAdapter::Kind::LldbDap:
        return "lldb-dap";
    case DebugAdapter::Kind::CodeLldb:
        return "codelldb";
    case DebugAdapter::Kind::Java:
        return "java";
    case DebugAdapter::Kind::Other:
        return "other";
    }
    return "gdb";
}

DebugAdapter::Kind adapterKindOf(const fs::path& program)
{
    std::string name = program.filename().string();
    for (char& c : name)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    if (name.find("codelldb") != std::string::npos)
        return DebugAdapter::Kind::CodeLldb;
    return name.find("lldb") != std::string::npos ? DebugAdapter::Kind::LldbDap : DebugAdapter::Kind::Gdb;
}

std::vector<std::string> adapterCommand(DebugAdapter::Kind kind, const std::string& program)
{
    if (kind == DebugAdapter::Kind::Gdb)
        return {program, "-q", "-i=dap"};
    if (kind == DebugAdapter::Kind::CodeLldb) {
        // CodeLLDB ships its LLDB beside the adapter: extension/adapter/codelldb, extension/lldb/...
        const fs::path lldb = fs::path(program).parent_path().parent_path() / "lldb";
#if defined(_WIN32)
        const fs::path library = lldb / "bin" / "liblldb.dll";
#elif defined(__APPLE__)
        const fs::path library = lldb / "lib" / "liblldb.dylib";
#else
        const fs::path library = lldb / "lib" / "liblldb.so";
#endif
        std::error_code ec;
        if (fs::is_regular_file(library, ec))
            return {program, "--liblldb", library.string()};
    }
    return {program};
}

std::vector<DebugAdapter::Kind> adapterOrder(DebugToolchain toolchain, bool macos)
{
    using Kind = DebugAdapter::Kind;
    if (toolchain == DebugToolchain::Msvc)
        return {Kind::LldbDap, Kind::CodeLldb};
    if (macos)
        return {Kind::LldbDap, Kind::CodeLldb};
    if (toolchain == DebugToolchain::Clang)
        return {Kind::LldbDap, Kind::CodeLldb, Kind::Gdb};
    return {Kind::Gdb, Kind::LldbDap, Kind::CodeLldb};
}

namespace {

/**
 * [pattern]'s folders: a "*" in one of its parts matches any name there (llvm-* in /usr/lib); the highest version
 * (the number the "*" starts with) first
 */
std::vector<fs::path> expandFolder(const std::string& pattern)
{
    const fs::path path(pattern);
    fs::path base, rest;
    std::string wild;
    for (const fs::path& part : path) {
        if (!wild.empty())
            rest /= part;
        else if (part.string().find('*') != std::string::npos)
            wild = part.string();
        else
            base /= part;
    }
    if (wild.empty())
        return {path};
    const std::size_t star = wild.find('*');
    const std::string before = wild.substr(0, star), after = wild.substr(star + 1);
    std::vector<std::pair<int, fs::path>> found;
    std::error_code ec;
    for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() < before.size() + after.size() || name.compare(0, before.size(), before) != 0 ||
            name.compare(name.size() - after.size(), after.size(), after) != 0)
            continue;
        int version = 0;
        for (std::size_t i = before.size(); i < name.size() && name[i] >= '0' && name[i] <= '9'; ++i)
            version = version * 10 + (name[i] - '0');
        found.emplace_back(version, rest.empty() ? it->path() : it->path() / rest);
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<fs::path> out;
    for (const auto& entry : found)
        out.push_back(entry.second);
    return out;
}

/** [names] in each of [folders] (with .exe on Windows); the first that's a file */
std::string findIn(const std::vector<std::string>& folders, const std::vector<std::string>& names)
{
#ifdef _WIN32
    const std::string suffix = ".exe";
#else
    const std::string suffix;
#endif
    std::error_code ec;
    for (const std::string& pattern : folders)
        for (const fs::path& folder : expandFolder(pattern))
            for (const std::string& name : names)
                if (const fs::path candidate = folder / (name + suffix); fs::is_regular_file(candidate, ec))
                    return candidate.string();
    return {};
}

std::string home()
{
#ifdef _WIN32
    const char* value = std::getenv("USERPROFILE");
#else
    const char* value = std::getenv("HOME");
#endif
    return value ? value : "";
}

} // namespace

std::optional<DebugAdapter> findDebugAdapter(const std::string& choice, const std::string& path, DebugToolchain toolchain,
                                             const std::string& downloaded)
{
    auto make = [](DebugAdapter::Kind kind, const std::string& program) {
        return DebugAdapter{.kind = kind, .id = adapterId(kind), .command = adapterCommand(kind, program)};
    };
    if (!path.empty()) {
        const std::string found = findOnPath(path);
        if (found.empty() && !fs::exists(path))
            return std::nullopt;
        return make(adapterKindOf(path), found.empty() ? path : found);
    }
    auto lldb = [&]() -> std::optional<DebugAdapter> {
        for (const char* name : {"lldb-dap", "lldb-vscode"})
            if (const std::string found = findOnPath(name); !found.empty())
                return make(DebugAdapter::Kind::LldbDap, found);
        // Versioned, as Debian and Ubuntu install them: the newest first
        for (int version = 30; version >= 11; --version)
            for (const char* name : {"lldb-dap-", "lldb-vscode-"})
                if (const std::string found = findOnPath(name + std::to_string(version)); !found.empty())
                    return make(DebugAdapter::Kind::LldbDap, found);
        // Where LLVM, Xcode and Homebrew put it, off PATH
#if defined(_WIN32)
        const std::vector<std::string> folders{"C:/Program Files/LLVM/bin", "C:/Program Files (x86)/LLVM/bin"};
#elif defined(__APPLE__)
        const std::vector<std::string> folders{"/Library/Developer/CommandLineTools/usr/bin",
                                               "/Applications/Xcode.app/Contents/Developer/usr/bin",
                                               "/opt/homebrew/opt/llvm/bin", "/usr/local/opt/llvm/bin"};
#else
        const std::vector<std::string> folders{"/usr/lib/llvm-*/bin", "/usr/local/opt/llvm/bin"};
#endif
        if (const std::string found = findIn(folders, {"lldb-dap", "lldb-vscode"}); !found.empty())
            return make(DebugAdapter::Kind::LldbDap, found);
        return std::nullopt;
    };
    auto gdb = [&]() -> std::optional<DebugAdapter> {
        if (const std::string found = findOnPath("gdb"); !found.empty())
            return make(DebugAdapter::Kind::Gdb, found);
        // Not guessed in C:/msys64: any user can create folders at the root of C:, so a gdb there may be planted.
        // MSYS2's gdb is used from PATH, or debugger.path
        return std::nullopt;
    };
    auto codelldb = [&]() -> std::optional<DebugAdapter> {
        std::error_code ec;
        if (!downloaded.empty() && fs::is_regular_file(downloaded, ec))
            return make(DebugAdapter::Kind::CodeLldb, downloaded);
        // VS Code's CodeLLDB extension has it too
        if (const std::string h = home(); !h.empty())
            if (const std::string found = findIn({h + "/.vscode/extensions/vadimcn.vscode-lldb-*/adapter"}, {"codelldb"});
                !found.empty())
                return make(DebugAdapter::Kind::CodeLldb, found);
        return std::nullopt;
    };
    auto find = [&](DebugAdapter::Kind kind) {
        switch (kind) {
        case DebugAdapter::Kind::Gdb:
            return gdb();
        case DebugAdapter::Kind::LldbDap:
            return lldb();
        case DebugAdapter::Kind::CodeLldb:
            return codelldb();
        case DebugAdapter::Kind::Java:
        case DebugAdapter::Kind::Other:
            break;
        }
        return std::optional<DebugAdapter>();
    };
    if (choice == "gdb")
        return gdb();
    if (choice == "lldb-dap")
        return lldb();
    if (choice == "codelldb")
        return codelldb();
#ifdef __APPLE__
    const bool macos = true;
#else
    const bool macos = false;
#endif
    for (DebugAdapter::Kind kind : adapterOrder(toolchain, macos))
        if (auto found = find(kind))
            return found;
    return std::nullopt;
}

nlohmann::json launchArguments(DebugAdapter::Kind kind, const fs::path& program, const std::vector<std::string>& args,
                               const fs::path& cwd, const std::vector<std::pair<std::string, std::string>>& environment)
{
    nlohmann::json json = {{"program", program.string()}, {"args", args}, {"cwd", cwd.string()}};
    if (kind == DebugAdapter::Kind::Gdb || kind == DebugAdapter::Kind::CodeLldb) {
        // gdb and CodeLLDB take the environment as an object
        nlohmann::json env = nlohmann::json::object();
        for (const auto& [name, value] : environment)
            env[name] = value;
        json["env"] = std::move(env);
        if (kind == DebugAdapter::Kind::Gdb) {
            json["stopAtBeginningOfMainSubprogram"] = false; // it stops only where breakpoints say
        } else {
            json["stopOnEntry"] = false;
            // The program's output comes as output events, as with the others, not through a terminal CodeMan would
            // be asked for (runInTerminal). "terminal" is the older name
            json["console"] = "internalConsole";
            json["terminal"] = "console";
            json["sourceLanguages"] = {"cpp"};
        }
    } else {
        // lldb-dap takes "NAME=value" strings
        nlohmann::json env = nlohmann::json::array();
        for (const auto& [name, value] : environment)
            env.push_back(name + "=" + value);
        json["env"] = std::move(env);
        json["stopOnEntry"] = false;
    }
    return json;
}

nlohmann::json attachArguments(DebugAdapter::Kind kind, int pid, const fs::path& program)
{
    nlohmann::json json = {{"pid", pid}};
    if (!program.empty())
        json["program"] = program.string();
    if (kind != DebugAdapter::Kind::Gdb)
        json["stopOnEntry"] = false;
    return json;
}

std::string gdbLocation(const fs::path& file, int line)
{
    std::string quoted;
    for (char c : file.generic_string()) {
        if (c == '"' || c == '\\')
            quoted += '\\';
        quoted += c;
    }
    return "-source \"" + quoted + "\" -line " + std::to_string(line + 1);
}

namespace {

void putConditions(nlohmann::json& json, const std::string& condition, const std::string& hitCondition,
                   DebugAdapter::Kind kind)
{
    if (!condition.empty())
        json["condition"] = condition;
    if (!validHitCondition(hitCondition))
        return;
    // gdb makes it the ignore count; lldb-dap ignores one fewer; CodeLLDB takes a comparison
    const int hit = std::stoi(hitCondition);
    if (kind == DebugAdapter::Kind::LldbDap)
        json["hitCondition"] = hitCondition;
    else if (kind == DebugAdapter::Kind::CodeLldb)
        json["hitCondition"] = ">= " + hitCondition;
    else if (hit > 1)
        json["hitCondition"] = std::to_string(hit - 1);
}

} // namespace

nlohmann::json breakpointArguments(const LineBreakpoint& b, DebugAdapter::Kind kind)
{
    nlohmann::json json = {{"line", b.line + 1}};
    putConditions(json, b.condition, b.hitCondition, kind);
    if (!b.logMessage.empty())
        json["logMessage"] = b.logMessage;
    return json;
}

nlohmann::json breakpointArguments(const FunctionBreakpoint& b, DebugAdapter::Kind kind)
{
    nlohmann::json json = {{"name", b.name}};
    putConditions(json, b.condition, b.hitCondition, kind);
    return json;
}

std::vector<std::string> exceptionFilters(const nlohmann::json& available, bool thrown, bool caught)
{
    std::vector<std::string> out;
    if (!available.is_array())
        return out;
    for (const nlohmann::json& f : available) {
        const std::string id = f.is_object() ? f.value("filter", std::string()) : std::string();
        const bool isThrow = id == "throw" || id == "rethrow" || id == "cpp_throw";
        const bool isCatch = id == "catch" || id == "cpp_catch";
        if ((thrown && isThrow) || (caught && isCatch))
            out.push_back(id);
    }
    return out;
}

bool validHitCondition(const std::string& text)
{
    if (text.empty() || text.size() > 9)
        return false;
    for (char c : text)
        if (c < '0' || c > '9')
            return false;
    return std::stoi(text) >= 1;
}

namespace {

bool nameChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

/** For each byte of [line], whether it's code: not in a comment or a string */
std::vector<bool> codeBytes(const std::string& line)
{
    std::vector<bool> code(line.size(), true);
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote) {
            code[i] = false;
            if (c == '\\')
                code[std::min(i + 1, line.size() - 1)] = false, ++i;
            else if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
            code[i] = false;
        } else if (c == '/' && i + 1 < line.size() && (line[i + 1] == '/' || line[i + 1] == '*')) {
            // The rest of the line (a block comment's end isn't looked for: values are a hint)
            std::fill(code.begin() + std::ptrdiff_t(i), code.end(), false);
            break;
        }
    }
    return code;
}

/** Where the member access before byte [at] starts (the '.' or "->"), or npos */
std::size_t memberAccessBefore(const std::string& line, std::size_t at)
{
    std::size_t i = at;
    while (i > 0 && (line[i - 1] == ' ' || line[i - 1] == '\t'))
        --i;
    if (i >= 1 && line[i - 1] == '.')
        return i - 1;
    if (i >= 2 && line[i - 1] == '>' && line[i - 2] == '-')
        return i - 2;
    return std::string::npos;
}

std::string shortValue(std::string value)
{
    for (char& c : value)
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
    if (value.size() > 60) {
        std::size_t cut = 57;
        while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xC0) == 0x80)
            --cut; // not in the middle of a character
        value = value.substr(0, cut) + "…";
    }
    return value;
}

} // namespace

std::string expressionAt(const std::string& line, std::size_t column, std::size_t* start)
{
    if (column > line.size())
        return {};
    // On a name, or just after one
    std::size_t at = column;
    if (at == line.size() || !nameChar(line[at])) {
        if (at == 0 || !nameChar(line[at - 1]))
            return {};
        --at;
    }
    const std::vector<bool> code = codeBytes(line);
    if (!code[at])
        return {};
    std::size_t from = at, to = at;
    while (from > 0 && nameChar(line[from - 1]))
        --from;
    while (to < line.size() && nameChar(line[to]))
        ++to;
    if (std::isdigit(static_cast<unsigned char>(line[from])))
        return {}; // a number
    // The names it's a member of: a.b->c
    std::size_t begin = from;
    for (std::size_t access; (access = memberAccessBefore(line, begin)) != std::string::npos;) {
        std::size_t name = access;
        while (name > 0 && (line[name - 1] == ' ' || line[name - 1] == '\t'))
            --name;
        std::size_t nameStart = name;
        while (nameStart > 0 && nameChar(line[nameStart - 1]))
            --nameStart;
        if (nameStart == name || std::isdigit(static_cast<unsigned char>(line[nameStart])))
            break; // f().x, (a).x: not a name, so just the member
        begin = nameStart;
    }
    if (start)
        *start = begin;
    std::string out;
    for (std::size_t i = begin; i < to; ++i)
        if (line[i] != ' ' && line[i] != '\t')
            out += line[i];
    return out;
}

std::vector<std::pair<int, std::string>> inlineValues(const std::vector<std::string>& lines, int first,
                                                      const std::vector<std::pair<std::string, std::string>>& values)
{
    std::vector<std::pair<int, std::string>> out;
    if (lines.empty() || values.empty())
        return out;
    // From the function's first line: the last one at the left edge with a parenthesis, at or above the stop
    std::size_t top = 0;
    for (std::size_t i = lines.size(); i-- > 0;) {
        const std::string& text = lines[i];
        if (!text.empty() && nameChar(text[0]) && text.find('(') != std::string::npos) {
            top = i;
            break;
        }
    }
    for (std::size_t i = top; i < lines.size(); ++i) {
        const std::string& text = lines[i];
        const std::vector<bool> code = codeBytes(text);
        std::vector<std::string> named;
        for (std::size_t at = 0; at < text.size();) {
            if (!nameChar(text[at]) || !code[at]) {
                ++at;
                continue;
            }
            std::size_t end = at;
            while (end < text.size() && nameChar(text[end]))
                ++end;
            const std::string name = text.substr(at, end - at);
            const bool member = memberAccessBefore(text, at) != std::string::npos;
            if (!member && std::find(named.begin(), named.end(), name) == named.end())
                for (const auto& [known, value] : values)
                    if (known == name) {
                        named.push_back(name);
                        break;
                    }
            at = end;
        }
        std::string shown;
        for (const std::string& name : named)
            for (const auto& [known, value] : values)
                if (known == name) {
                    shown += (shown.empty() ? "" : ", ") + name + " = " + shortValue(value);
                    break;
                }
        if (!shown.empty())
            out.emplace_back(first + int(i), shown);
    }
    return out;
}

std::vector<const LineBreakpoint*> Breakpoints::in(const fs::path& file) const
{
    std::vector<const LineBreakpoint*> out;
    for (const LineBreakpoint& b : all_)
        if (b.file == file)
            out.push_back(&b);
    return out;
}

std::vector<fs::path> Breakpoints::files() const
{
    std::vector<fs::path> out;
    for (const LineBreakpoint& b : all_)
        if (out.empty() || out.back() != b.file)
            out.push_back(b.file);
    return out;
}

const LineBreakpoint* Breakpoints::find(const fs::path& file, int line) const
{
    for (const LineBreakpoint& b : all_)
        if (b.file == file && b.line == line)
            return &b;
    return nullptr;
}

void Breakpoints::sort()
{
    std::stable_sort(all_.begin(), all_.end(), [](const LineBreakpoint& a, const LineBreakpoint& b) {
        return a.file != b.file ? a.file < b.file : a.line < b.line;
    });
    all_.erase(std::unique(all_.begin(), all_.end()), all_.end());
}

bool Breakpoints::toggle(const fs::path& file, int line)
{
    if (find(file, line)) {
        remove(file, line);
        return false;
    }
    add({.file = file, .line = line});
    return true;
}

void Breakpoints::add(LineBreakpoint breakpoint)
{
    if (breakpoint.line < 0)
        return;
    remove(breakpoint.file, breakpoint.line);
    all_.push_back(std::move(breakpoint));
    sort();
}

bool Breakpoints::setEnabled(const fs::path& file, int line, bool enabled)
{
    for (LineBreakpoint& b : all_)
        if (b.file == file && b.line == line) {
            b.enabled = enabled;
            return true;
        }
    return false;
}

const FunctionBreakpoint* Breakpoints::findFunction(const std::string& name) const
{
    for (const FunctionBreakpoint& b : functions_)
        if (b.name == name)
            return &b;
    return nullptr;
}

void Breakpoints::addFunction(FunctionBreakpoint breakpoint)
{
    if (breakpoint.name.empty())
        return;
    for (FunctionBreakpoint& b : functions_)
        if (b.name == breakpoint.name) {
            b = std::move(breakpoint);
            return;
        }
    functions_.push_back(std::move(breakpoint));
}

void Breakpoints::removeFunction(const std::string& name)
{
    std::erase_if(functions_, [&](const FunctionBreakpoint& b) { return b.name == name; });
}

bool Breakpoints::setFunctionEnabled(const std::string& name, bool enabled)
{
    for (FunctionBreakpoint& b : functions_)
        if (b.name == name) {
            b.enabled = enabled;
            return true;
        }
    return false;
}

void Breakpoints::remove(const fs::path& file, int line)
{
    std::erase_if(all_, [&](const LineBreakpoint& b) { return b.file == file && b.line == line; });
}

bool Breakpoints::textChanged(const fs::path& file, int line, int column, int removed, int inserted)
{
    if (removed == 0 && inserted == 0)
        return false;
    bool changed = false;
    // A line break typed at a line's start pushes the whole line down
    const bool pushed = removed == 0 && column == 0;
    for (auto it = all_.begin(); it != all_.end();) {
        if (it->file != file) {
            ++it;
            continue;
        }
        if (it->line > line + removed || (pushed && it->line == line)) {
            it->line += inserted - removed;
            changed = true;
        } else if (it->line > line) {
            it = all_.erase(it); // its line went
            changed = true;
            continue;
        }
        ++it;
    }
    if (changed)
        sort();
    return changed;
}

void Breakpoints::setVerified(const fs::path& file, const std::vector<std::pair<bool, std::string>>& results)
{
    std::size_t i = 0;
    for (LineBreakpoint& b : all_)
        if (b.file == file && b.enabled) {
            if (i < results.size()) {
                b.verified = results[i].first;
                b.message = results[i].second;
            }
            ++i;
        }
}

void Breakpoints::setVerified(const fs::path& file, int line, bool verified, const std::string& message)
{
    for (LineBreakpoint& b : all_)
        if (b.file == file && b.line == line) {
            b.verified = verified;
            b.message = message;
        }
}

void Breakpoints::setFunctionsVerified(const std::vector<std::pair<bool, std::string>>& results)
{
    std::size_t i = 0;
    for (FunctionBreakpoint& b : functions_)
        if (b.enabled) {
            if (i < results.size()) {
                b.verified = results[i].first;
                b.message = results[i].second;
            }
            ++i;
        }
}

void Breakpoints::setFunctionVerified(const std::string& name, bool verified, const std::string& message)
{
    for (FunctionBreakpoint& b : functions_)
        if (b.name == name) {
            b.verified = verified;
            b.message = message;
        }
}

void Breakpoints::clearVerified()
{
    for (LineBreakpoint& b : all_) {
        b.verified = false;
        b.message.clear();
    }
    for (FunctionBreakpoint& b : functions_) {
        b.verified = false;
        b.message.clear();
    }
}

namespace {

/** A breakpoint's conditions, for the session file: only those it has */
void writeConditions(nlohmann::json& json, const std::string& condition, const std::string& hitCondition)
{
    if (!condition.empty())
        json["condition"] = condition;
    if (!hitCondition.empty())
        json["hitCondition"] = hitCondition;
}

std::string stringOf(const nlohmann::json& json, const char* key)
{
    const auto it = json.find(key);
    return it != json.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool boolOf(const nlohmann::json& json, const char* key, bool fallback)
{
    const auto it = json.find(key);
    return it != json.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

} // namespace

nlohmann::json Breakpoints::toJson(const fs::path& root) const
{
    nlohmann::json lines = nlohmann::json::array();
    for (const LineBreakpoint& b : all_) {
        const fs::path relative = b.file.lexically_relative(root);
        const bool inside = !relative.empty() && *relative.begin() != "..";
        nlohmann::json json = {{"file", (inside ? relative : b.file).generic_string()}, {"line", b.line}, {"enabled", b.enabled}};
        writeConditions(json, b.condition, b.hitCondition);
        if (!b.logMessage.empty())
            json["logMessage"] = b.logMessage;
        lines.push_back(std::move(json));
    }
    nlohmann::json functions = nlohmann::json::array();
    for (const FunctionBreakpoint& b : functions_) {
        nlohmann::json json = {{"name", b.name}, {"enabled", b.enabled}};
        writeConditions(json, b.condition, b.hitCondition);
        functions.push_back(std::move(json));
    }
    return {{"lines", std::move(lines)},
            {"functions", std::move(functions)},
            {"exceptions", {{"thrown", thrown_}, {"caught", caught_}}}};
}

Breakpoints Breakpoints::fromJson(const nlohmann::json& json, const fs::path& root)
{
    Breakpoints out;
    // Before function breakpoints, the session kept a plain list of line breakpoints
    const nlohmann::json* lines = json.is_array() ? &json : nullptr;
    if (json.is_object()) {
        if (const auto it = json.find("lines"); it != json.end() && it->is_array())
            lines = &*it;
        if (const auto it = json.find("functions"); it != json.end() && it->is_array())
            for (const nlohmann::json& f : *it)
                if (f.is_object() && !stringOf(f, "name").empty())
                    out.addFunction({.name = stringOf(f, "name"),
                                     .enabled = boolOf(f, "enabled", true),
                                     .condition = stringOf(f, "condition"),
                                     .hitCondition = stringOf(f, "hitCondition")});
        if (const auto it = json.find("exceptions"); it != json.end() && it->is_object())
            out.setExceptions(boolOf(*it, "thrown", false), boolOf(*it, "caught", false));
    }
    if (!lines)
        return out;
    for (const nlohmann::json& b : *lines) {
        if (!b.is_object() || stringOf(b, "file").empty())
            continue;
        const fs::path file(stringOf(b, "file"));
        out.all_.push_back({.file = (file.is_absolute() ? file : root / file).lexically_normal(),
                            .line = b.contains("line") && b["line"].is_number_integer() ? b["line"].get<int>() : -1,
                            .enabled = boolOf(b, "enabled", true),
                            .condition = stringOf(b, "condition"),
                            .hitCondition = stringOf(b, "hitCondition"),
                            .logMessage = stringOf(b, "logMessage")});
    }
    std::erase_if(out.all_, [](const LineBreakpoint& b) { return b.line < 0; });
    out.sort();
    return out;
}

} // namespace cm
