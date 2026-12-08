#include "RunConfigs.hpp"

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

Json RunConfiguration::toJson() const
{
    return {{"name", name},           {"target", target},           {"arguments", arguments},
            {"workingDir", workingDir}, {"environment", environment}, {"buildFirst", buildFirst},
            {"generated", generated}, {"mainClass", mainClass}, {"javaProject", javaProject}, {"language", language}};
}

RunConfiguration RunConfiguration::fromJson(const Json& json)
{
    RunConfiguration c;
    if (!json.is_object())
        return c;
    c.name = json.value("name", std::string());
    c.target = json.value("target", std::string());
    c.arguments = json.value("arguments", std::string());
    c.workingDir = json.value("workingDir", std::string());
    c.environment = json.value("environment", std::string());
    c.buildFirst = json.value("buildFirst", true);
    c.generated = json.value("generated", true);
    c.mainClass = json.value("mainClass", std::string());
    c.javaProject = json.value("javaProject", std::string());
    c.language = json.value("language", std::string());
    return c;
}

std::vector<std::string> splitArguments(std::string_view text)
{
    std::vector<std::string> out;
    std::string current;
    bool inWord = false;
    char quote = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote == '\'') {
            if (c == '\'')
                quote = 0;
            else
                current += c;
        } else if (quote == '"') {
            if (c == '"')
                quote = 0;
            else if (c == '\\' && i + 1 < text.size() && std::string_view("\"\\$`").find(text[i + 1]) != std::string_view::npos)
                current += text[++i];
            else
                current += c;
        } else if (c == '\'' || c == '"') {
            quote = c;
            inWord = true;
        } else if (c == '\\' && i + 1 < text.size()) {
            current += text[++i];
            inWord = true;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (inWord)
                out.push_back(std::move(current));
            current.clear();
            inWord = false;
        } else {
            current += c;
            inWord = true;
        }
    }
    if (inWord)
        out.push_back(std::move(current));
    return out;
}

std::vector<std::pair<std::string, std::string>> parseEnvironment(std::string_view text)
{
    std::vector<std::pair<std::string, std::string>> out;
    auto trim = [](std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
            s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
            s.remove_suffix(1);
        return s;
    };
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find_first_of(";\n", start);
        if (end == std::string_view::npos)
            end = text.size();
        const std::string_view entry = trim(text.substr(start, end - start));
        const std::size_t equals = entry.find('=');
        if (equals != std::string_view::npos && equals > 0)
            out.emplace_back(std::string(trim(entry.substr(0, equals))), std::string(entry.substr(equals + 1)));
        start = end + 1;
    }
    return out;
}

void syncRunConfigurations(std::vector<RunConfiguration>& configs, const CMakeModel& model)
{
    auto isExecutable = [&](const std::string& name) {
        const CMakeTarget* t = model.target(name);
        return t && t->type == "EXECUTABLE";
    };
    // Java programs aren't CMake targets: syncJavaConfigurations keeps those
    std::erase_if(configs, [&](const RunConfiguration& c) { return c.generated && !c.java() && !isExecutable(c.target); });
    for (const CMakeTarget& t : model.targets) {
        if (t.type != "EXECUTABLE")
            continue;
        const bool has = std::any_of(configs.begin(), configs.end(), [&](const RunConfiguration& c) { return c.target == t.name; });
        if (has)
            continue;
        RunConfiguration c;
        c.name = t.name;
        // Names are unique: a user's configuration may have taken this one
        for (int n = 2; std::any_of(configs.begin(), configs.end(), [&](const RunConfiguration& o) { return o.name == c.name; }); ++n)
            c.name = t.name + " (" + std::to_string(n) + ")";
        c.target = t.name;
        configs.push_back(std::move(c));
    }
}

void syncJavaConfigurations(std::vector<RunConfiguration>& configs, const std::vector<JavaMainClass>& mains,
                            const std::string& language)
{
    auto has = [&](const std::string& mainClass) {
        return std::any_of(mains.begin(), mains.end(), [&](const JavaMainClass& m) { return m.mainClass == mainClass; });
    };
    std::erase_if(configs, [&](const RunConfiguration& c) {
        return c.generated && c.java() && c.language == language && !has(c.mainClass);
    });
    for (const JavaMainClass& m : mains) {
        if (std::any_of(configs.begin(), configs.end(), [&](const RunConfiguration& c) { return c.mainClass == m.mainClass; }))
            continue;
        RunConfiguration c;
        const std::size_t dot = m.mainClass.rfind('.');
        const std::string simple = dot == std::string::npos ? m.mainClass : m.mainClass.substr(dot + 1);
        c.name = simple;
        for (int n = 2; std::any_of(configs.begin(), configs.end(), [&](const RunConfiguration& o) { return o.name == c.name; }); ++n)
            c.name = simple + " (" + std::to_string(n) + ")";
        c.mainClass = m.mainClass;
        c.javaProject = m.projectName;
        c.language = language;
        configs.push_back(std::move(c));
    }
}

fs::path runWorkingDir(const RunConfiguration& config, const fs::path& projectRoot, const fs::path& executable)
{
    if (config.workingDir.empty())
        return executable.parent_path();
    fs::path dir(config.workingDir);
    if (dir.is_relative())
        dir = projectRoot / dir;
    return dir.lexically_normal();
}

} // namespace cm
