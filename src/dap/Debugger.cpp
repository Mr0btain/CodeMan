#include "Debugger.hpp"

#include "core/Process.hpp"

#include <algorithm>
#include <cctype>

namespace cm {

namespace fs = std::filesystem;

DebugAdapter::Kind adapterKindOf(const fs::path& program)
{
    std::string name = program.filename().string();
    for (char& c : name)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return name.find("lldb") != std::string::npos ? DebugAdapter::Kind::LldbDap : DebugAdapter::Kind::Gdb;
}

std::vector<std::string> adapterCommand(DebugAdapter::Kind kind, const std::string& program)
{
    if (kind == DebugAdapter::Kind::Gdb)
        return {program, "-q", "-i=dap"};
    return {program};
}

std::optional<DebugAdapter> findDebugAdapter(const std::string& choice, const std::string& path, bool preferLldb)
{
    auto make = [](DebugAdapter::Kind kind, const std::string& program) {
        return DebugAdapter{.kind = kind,
                            .id = kind == DebugAdapter::Kind::Gdb ? "gdb" : "lldb-dap",
                            .command = adapterCommand(kind, program)};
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
        return std::nullopt;
    };
    auto gdb = [&]() -> std::optional<DebugAdapter> {
        if (const std::string found = findOnPath("gdb"); !found.empty())
            return make(DebugAdapter::Kind::Gdb, found);
        return std::nullopt;
    };
    if (choice == "gdb")
        return gdb();
    if (choice == "lldb-dap")
        return lldb();
    if (preferLldb) {
        if (auto found = lldb())
            return found;
        return gdb();
    }
    if (auto found = gdb())
        return found;
    return lldb();
}

nlohmann::json launchArguments(DebugAdapter::Kind kind, const fs::path& program, const std::vector<std::string>& args,
                               const fs::path& cwd, const std::vector<std::pair<std::string, std::string>>& environment)
{
    nlohmann::json json = {{"program", program.string()}, {"args", args}, {"cwd", cwd.string()}};
    if (kind == DebugAdapter::Kind::Gdb) {
        // gdb takes the environment as an object, and stops only where breakpoints say
        nlohmann::json env = nlohmann::json::object();
        for (const auto& [name, value] : environment)
            env[name] = value;
        json["env"] = std::move(env);
        json["stopAtBeginningOfMainSubprogram"] = false;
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

namespace {

void putConditions(nlohmann::json& json, const std::string& condition, const std::string& hitCondition,
                   DebugAdapter::Kind kind)
{
    if (!condition.empty())
        json["condition"] = condition;
    if (!validHitCondition(hitCondition))
        return;
    // gdb makes it the ignore count; lldb-dap ignores one fewer
    const int hit = std::stoi(hitCondition);
    if (kind == DebugAdapter::Kind::LldbDap)
        json["hitCondition"] = hitCondition;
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
