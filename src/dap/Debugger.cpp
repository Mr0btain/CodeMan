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
    all_.push_back(std::move(breakpoint));
    sort();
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

void Breakpoints::clearVerified()
{
    for (LineBreakpoint& b : all_) {
        b.verified = false;
        b.message.clear();
    }
}

nlohmann::json Breakpoints::toJson(const fs::path& root) const
{
    nlohmann::json out = nlohmann::json::array();
    for (const LineBreakpoint& b : all_) {
        const fs::path relative = b.file.lexically_relative(root);
        const bool inside = !relative.empty() && *relative.begin() != "..";
        out.push_back({{"file", (inside ? relative : b.file).generic_string()}, {"line", b.line}, {"enabled", b.enabled}});
    }
    return out;
}

Breakpoints Breakpoints::fromJson(const nlohmann::json& json, const fs::path& root)
{
    Breakpoints out;
    if (!json.is_array())
        return out;
    for (const nlohmann::json& b : json) {
        if (!b.is_object() || !b.contains("file") || !b["file"].is_string())
            continue;
        const fs::path file(b["file"].get<std::string>());
        out.all_.push_back({.file = (file.is_absolute() ? file : root / file).lexically_normal(),
                            .line = b.value("line", -1),
                            .enabled = b.value("enabled", true)});
    }
    std::erase_if(out.all_, [](const LineBreakpoint& b) { return b.line < 0; });
    out.sort();
    return out;
}

} // namespace cm
