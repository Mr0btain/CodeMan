#include "CMake.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

/** A JSON file, or null if it's missing or isn't JSON (with why in [error]) */
Json readJson(const fs::path& path, std::string* error = nullptr)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return Json();
    std::stringstream text;
    text << in.rdbuf();
    try {
        return Json::parse(text.str());
    } catch (const Json::exception& e) {
        if (error)
            *error = path.filename().string() + " isn't valid JSON: " + e.what();
        return Json();
    }
}

const char* hostSystemName()
{
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "Darwin";
#else
    return "Linux";
#endif
}

/** A cache variable's value: "Debug", {"type": ..., "value": "Debug"}, or true/false */
std::string cacheValue(const Json& value)
{
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return value.get<bool>() ? "ON" : "OFF";
    if (value.is_object() && value.contains("value"))
        return cacheValue(value["value"]);
    return {};
}

struct PresetFiles {
    fs::path root;
    // In file order, CMakePresets.json's first
    std::vector<Json> presets;
    std::map<std::string, std::size_t> byName;
    std::vector<std::string>* errors = nullptr;

    void error(const std::string& what) const
    {
        if (errors)
            errors->push_back(what);
    }

    const Json* find(const std::string& name) const
    {
        const auto it = byName.find(name);
        return it == byName.end() ? nullptr : &presets[it->second];
    }

    /** [name]'s parents, nearest first, as the order their fields count in */
    std::vector<const Json*> chain(const Json& preset, int depth = 0) const
    {
        std::vector<const Json*> out = {&preset};
        if (depth > 16)
            return out;
        const Json inherits = preset.value("inherits", Json());
        std::vector<std::string> parents;
        if (inherits.is_string())
            parents.push_back(inherits.get<std::string>());
        else if (inherits.is_array())
            for (const Json& p : inherits)
                if (p.is_string())
                    parents.push_back(p.get<std::string>());
        for (const std::string& parent : parents) {
            const Json* p = find(parent);
            if (!p) {
                error("preset " + preset.value("name", std::string()) + " inherits " + parent + ", which isn't there");
                continue;
            }
            for (const Json* q : chain(*p, depth + 1))
                out.push_back(q);
        }
        return out;
    }

    /** A field from the preset or the first parent that has it */
    Json field(const std::vector<const Json*>& chain, const char* key) const
    {
        for (const Json* p : chain)
            if (p->contains(key) && !(*p)[key].is_null())
                return (*p)[key];
        return Json();
    }

    std::string expand(std::string text, const std::string& presetName, const std::string& generator) const
    {
        const std::map<std::string, std::string> macros = {
            {"${sourceDir}", root.generic_string()},
            {"${sourceParentDir}", root.parent_path().generic_string()},
            {"${sourceDirName}", root.filename().string()},
            {"${presetName}", presetName},
            {"${generator}", generator},
            {"${hostSystemName}", hostSystemName()},
            {"${fileDir}", root.generic_string()},
            {"${dollar}", "$"},
#ifdef _WIN32
            {"${pathListSep}", ";"},
#else
            {"${pathListSep}", ":"},
#endif
        };
        for (int pass = 0; pass < 4; ++pass) {
            bool changed = false;
            for (const auto& [macro, value] : macros)
                for (std::size_t at = text.find(macro); at != std::string::npos; at = text.find(macro, at + value.size())) {
                    text.replace(at, macro.size(), value);
                    changed = true;
                }
            // $env{NAME} and $penv{NAME}: the environment CodeMan runs in
            for (const char* prefix : {"$env{", "$penv{"}) {
                for (std::size_t at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at)) {
                    const std::size_t close = text.find('}', at);
                    if (close == std::string::npos)
                        break;
                    const std::size_t start = at + std::string(prefix).size();
                    const char* value = std::getenv(text.substr(start, close - start).c_str());
                    text.replace(at, close + 1 - at, value ? value : "");
                    changed = true;
                }
            }
            if (!changed)
                break;
        }
        return text;
    }

    bool holds(const Json& condition, const std::string& presetName, const std::string& generator, int depth = 0) const
    {
        if (condition.is_null() || depth > 16)
            return true;
        if (condition.is_boolean())
            return condition.get<bool>();
        if (!condition.is_object())
            return true;
        const std::string type = condition.value("type", std::string());
        auto text = [&](const char* key) { return expand(condition.value(key, std::string()), presetName, generator); };
        auto list = [&] {
            std::vector<std::string> out;
            for (const Json& item : condition.value("list", Json::array()))
                if (item.is_string())
                    out.push_back(expand(item.get<std::string>(), presetName, generator));
            return out;
        };
        if (type == "const")
            return condition.value("value", true);
        if (type == "equals" || type == "notEquals")
            return (text("lhs") == text("rhs")) == (type == "equals");
        if (type == "inList" || type == "notInList") {
            const auto items = list();
            return (std::find(items.begin(), items.end(), text("string")) != items.end()) == (type == "inList");
        }
        if (type == "matches" || type == "notMatches") {
            try {
                return std::regex_search(text("string"), std::regex(text("regex"))) == (type == "matches");
            } catch (const std::regex_error&) {
                return false;
            }
        }
        if (type == "anyOf" || type == "allOf") {
            const Json conditions = condition.value("conditions", Json::array());
            bool any = false, all = true;
            for (const Json& c : conditions.is_array() ? conditions : Json::array()) {
                const bool h = holds(c, presetName, generator, depth + 1);
                any = any || h;
                all = all && h;
            }
            return type == "anyOf" ? any : all;
        }
        if (type == "not")
            return !holds(condition.value("condition", Json()), presetName, generator, depth + 1);
        return true;
    }
};

} // namespace

bool isCMakeProject(const fs::path& root)
{
    std::error_code ec;
    return !root.empty() && fs::is_regular_file(root / "CMakeLists.txt", ec);
}

std::vector<CMakeProfile> cmakeProfiles(const fs::path& root, std::vector<std::string>* errors)
{
    PresetFiles files;
    files.root = root;
    files.errors = errors;
    for (const char* name : {"CMakePresets.json", "CMakeUserPresets.json"}) {
        std::string error;
        const Json json = readJson(root / name, &error);
        if (!error.empty())
            files.error(error);
        const Json list = json.is_object() ? json.value("configurePresets", Json::array()) : Json::array();
        for (const Json& preset : list.is_array() ? list : Json::array()) {
            if (!preset.is_object() || !preset.contains("name") || !preset["name"].is_string())
                continue;
            files.byName[preset["name"].get<std::string>()] = files.presets.size();
            files.presets.push_back(preset);
        }
    }

    std::vector<CMakeProfile> out;
    for (const Json& preset : files.presets) {
        if (preset.value("hidden", false))
            continue;
        const std::string name = preset["name"].get<std::string>();
        const auto chain = files.chain(preset);
        const Json generator = files.field(chain, "generator");
        const std::string generatorName = generator.is_string() ? generator.get<std::string>() : std::string();
        // Its own condition and its parents'
        bool on = true;
        for (const Json* p : chain)
            on = on && files.holds(p->value("condition", Json()), name, generatorName);
        if (!on)
            continue;
        const Json binaryDir = files.field(chain, "binaryDir");
        if (!binaryDir.is_string()) {
            files.error("preset " + name + " has no binaryDir, so CodeMan can't tell where it builds");
            continue;
        }
        CMakeProfile profile;
        profile.name = name;
        profile.displayName = preset.value("displayName", name);
        profile.preset = true;
        fs::path dir = fs::path(files.expand(binaryDir.get<std::string>(), name, generatorName));
        profile.buildDir = (dir.is_absolute() ? dir : root / dir).lexically_normal();
        // CMAKE_BUILD_TYPE from the nearest preset that sets it
        for (const Json* p : chain) {
            const Json vars = p->value("cacheVariables", Json::object());
            if (vars.is_object() && vars.contains("CMAKE_BUILD_TYPE")) {
                profile.buildType = cacheValue(vars["CMAKE_BUILD_TYPE"]);
                break;
            }
        }
        out.push_back(std::move(profile));
    }
    if (out.empty()) {
        CMakeProfile debug;
        debug.name = debug.displayName = "Debug";
        debug.buildDir = root / "cmake-build-debug";
        debug.buildType = "Debug";
        out.push_back(std::move(debug));
    }
    return out;
}

std::vector<std::string> cmakeConfigureCommand(const std::string& cmake, const fs::path& root,
                                               const CMakeProfile& profile, bool ninja,
                                               const std::vector<std::string>& extra)
{
    std::vector<std::string> command = {cmake, "-S", root.string()};
    if (profile.preset) {
        command.insert(command.end(), {"--preset", profile.name});
    } else {
        command.insert(command.end(), {"-B", profile.buildDir.string()});
        if (!profile.buildType.empty())
            command.push_back("-DCMAKE_BUILD_TYPE=" + profile.buildType);
        // A build folder keeps the generator it was made with
        std::error_code ec;
        if (ninja && !fs::exists(profile.buildDir / "CMakeCache.txt", ec))
            command.insert(command.end(), {"-G", "Ninja"});
    }
    command.insert(command.end(), extra.begin(), extra.end());
    command.push_back("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON");
    return command;
}

bool isMultiConfigGenerator(const std::string& generator)
{
    return generator.rfind("Visual Studio", 0) == 0 || generator == "Xcode" || generator == "Ninja Multi-Config";
}

std::vector<std::string> cmakeBuildCommand(const std::string& cmake, const fs::path& buildDir, const std::string& target,
                                           BuildAction action, const std::string& generator,
                                           const std::string& configuration)
{
    std::vector<std::string> command = {cmake, "--build", buildDir.string()};
    if (isMultiConfigGenerator(generator) && !configuration.empty())
        command.insert(command.end(), {"--config", configuration});
    if (action == BuildAction::Clean)
        command.insert(command.end(), {"--target", "clean"});
    else if (!target.empty())
        command.insert(command.end(), {"--target", target});
    if (action == BuildAction::Rebuild)
        command.push_back("--clean-first");
    return command;
}

bool writeCMakeQuery(const fs::path& buildDir)
{
    const fs::path dir = buildDir / ".cmake/api/v1/query/client-codeman";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return false;
    const Json query = {{"requests",
                         {{{"kind", "codemodel"}, {"version", 2}},
                          {{"kind", "cmakeFiles"}, {"version", 1}}}}};
    std::ofstream out(dir / "query.json", std::ios::binary | std::ios::trunc);
    out << query.dump(2) << '\n';
    return bool(out);
}

const CMakeTarget* CMakeModel::target(const std::string& name) const
{
    for (const CMakeTarget& t : targets)
        if (t.name == name)
            return &t;
    return nullptr;
}

CMakeModel readCMakeReply(const fs::path& buildDir, const fs::path& sourceDir, const std::string& buildType)
{
    CMakeModel model;
    const fs::path replyDir = buildDir / ".cmake/api/v1/reply";
    std::error_code ec;
    // The newest index: their names sort by time
    fs::path index;
    for (const fs::directory_entry& entry : fs::directory_iterator(replyDir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("index-", 0) == 0 && entry.path().extension() == ".json" && (index.empty() || entry.path() > index))
            index = entry.path();
    }
    if (index.empty()) {
        model.error = "CMake hasn't described the project yet";
        return model;
    }
    try {
        const Json indexJson = readJson(index);
        if (!indexJson.is_object()) {
            model.error = "CMake's reply can't be read";
            return model;
        }
        const Json cmake = indexJson.value("cmake", Json::object());
        model.generator = cmake.value("generator", Json::object()).value("name", std::string());
        model.cmakeVersion = cmake.value("version", Json::object()).value("string", std::string());
        const Json responses = indexJson.value("reply", Json::object())
                                   .value("client-codeman", Json::object())
                                   .value("query.json", Json::object())
                                   .value("responses", Json::array());
        auto absolute = [](const fs::path& base, const std::string& path) {
            const fs::path p(path);
            return (p.is_absolute() ? p : base / p).lexically_normal();
        };
        bool haveModel = false;
        for (const Json& response : responses.is_array() ? responses : Json::array()) {
            if (!response.is_object() || !response.contains("jsonFile"))
                continue;
            const std::string kind = response.value("kind", std::string());
            const Json file = readJson(replyDir / response["jsonFile"].get<std::string>());
            if (!file.is_object())
                continue;
            if (kind == "cmakeFiles") {
                for (const Json& input : file.value("inputs", Json::array())) {
                    if (input.value("isExternal", false) || input.value("isGenerated", false) || !input.contains("path"))
                        continue;
                    model.cmakeFiles.push_back(absolute(sourceDir, input["path"].get<std::string>()));
                }
            } else if (kind == "codemodel") {
                const Json configurations = file.value("configurations", Json::array());
                if (!configurations.is_array() || configurations.empty())
                    continue;
                // The asked-for configuration, or the first
                Json configuration = configurations[0];
                for (const Json& c : configurations)
                    if (c.value("name", std::string()) == buildType)
                        configuration = c;
                model.configuration = configuration.value("name", std::string());
                const Json directories = configuration.value("directories", Json::array());
                for (const Json& t : configuration.value("targets", Json::array())) {
                    if (!t.contains("jsonFile"))
                        continue;
                    const Json target = readJson(replyDir / t["jsonFile"].get<std::string>());
                    if (!target.is_object())
                        continue;
                    CMakeTarget out;
                    out.name = target.value("name", std::string());
                    out.type = target.value("type", std::string());
                    for (const Json& a : target.value("artifacts", Json::array()))
                        if (a.contains("path"))
                            out.artifacts.push_back(absolute(buildDir, a["path"].get<std::string>()));
                    for (const Json& s : target.value("sources", Json::array()))
                        if (s.contains("path") && !s.value("isGenerated", false))
                            out.sources.push_back(absolute(sourceDir, s["path"].get<std::string>()));
                    out.folder = absolute(sourceDir, target.value("paths", Json::object()).value("source", std::string(".")));
                    model.targets.push_back(std::move(out));
                }
                haveModel = true;
            }
        }
        if (!haveModel) {
            model.error = "CMake's reply has no code model";
            return model;
        }
    } catch (const Json::exception& e) {
        model.error = std::string("CMake's reply can't be read: ") + e.what();
        return model;
    }
    // Executables first, then libraries, then the rest; by name within each
    auto rank = [](const std::string& type) {
        return type == "EXECUTABLE" ? 0 : type.find("LIBRARY") != std::string::npos ? 1 : 2;
    };
    std::stable_sort(model.targets.begin(), model.targets.end(), [&](const CMakeTarget& a, const CMakeTarget& b) {
        return rank(a.type) != rank(b.type) ? rank(a.type) < rank(b.type) : a.name < b.name;
    });
    std::sort(model.cmakeFiles.begin(), model.cmakeFiles.end());
    model.cmakeFiles.erase(std::unique(model.cmakeFiles.begin(), model.cmakeFiles.end()), model.cmakeFiles.end());
    if (fs::is_regular_file(buildDir / "compile_commands.json", ec))
        model.compileCommands = buildDir / "compile_commands.json";
    model.ok = true;
    return model;
}

std::string describeTargetType(const std::string& type)
{
    if (type == "EXECUTABLE")
        return "executable";
    if (type == "STATIC_LIBRARY")
        return "static library";
    if (type == "SHARED_LIBRARY")
        return "shared library";
    if (type == "MODULE_LIBRARY")
        return "module library";
    if (type == "OBJECT_LIBRARY")
        return "object library";
    if (type == "INTERFACE_LIBRARY")
        return "interface library";
    if (type == "UTILITY")
        return "custom target";
    return type;
}

} // namespace cm
