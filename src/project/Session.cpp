#include "Session.hpp"

#include "core/Settings.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

Json readJson(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return nullptr;
    std::stringstream text;
    text << in.rdbuf();
    return parseJsonc(text.str());
}

long long now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/** FNV-1a: a short stable name for a path, no crypto needed */
std::string hashText(const std::string& text)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(hash));
    return out;
}

} // namespace

void RecentProjects::load()
{
    projects_.clear();
    const Json json = readJson(file_);
    if (!json.is_array())
        return;
    for (const Json& item : json)
        if (item.is_object() && item.contains("path"))
            projects_.push_back({item.value("path", ""), item.value("name", ""), item.value("openedAt", 0ll)});
}

void RecentProjects::save() const
{
    Json json = Json::array();
    for (const RecentProject& p : projects_)
        json.push_back({{"path", p.path}, {"name", p.name}, {"openedAt", p.openedAt}});
    writeFileAtomically(file_, json.dump(2) + "\n");
}

void RecentProjects::opened(const fs::path& path)
{
    const std::string key = fs::absolute(path).lexically_normal().string();
    remove(key);
    std::string name = fs::path(key).filename().string();
    if (name.empty())
        name = fs::path(key).parent_path().filename().string();
    projects_.insert(projects_.begin(), {key, name, now()});
    if (projects_.size() > 20)
        projects_.resize(20);
    save();
}

void RecentProjects::remove(const std::string& path)
{
    const auto before = projects_.size();
    projects_.erase(std::remove_if(projects_.begin(), projects_.end(), [&](const RecentProject& p) { return p.path == path; }),
                    projects_.end());
    if (projects_.size() != before)
        save();
}

Json Session::toJson() const
{
    Json files = Json::array();
    for (const SessionFile& f : this->files)
        files.push_back({{"path", f.path}, {"caret", f.caret}, {"scroll", f.scroll}, {"group", f.group}});
    return {{"files", files},       {"active", active},
            {"activeGroup", activeGroup}, {"groups", groups},
            {"expandedFolders", expandedFolders}, {"recentFiles", recentFiles}, {"recentLocations", recentLocations.is_array() ? recentLocations : Json::array()}, {"projectWidth", projectWidth},
            {"splitRatio", splitRatio}, {"projectVisible", projectVisible}, {"toolWindows", toolWindows},
            {"cmakeProfile", cmakeProfile}, {"jdk", jdk}, {"trusted", trusted}, {"gitAllowedCommands", gitAllowedCommands}, {"buildTarget", buildTarget},
            {"runConfigurations", runConfigurations}, {"runConfiguration", runConfiguration},
            {"javaRun", javaRun.is_object() ? javaRun : nlohmann::json::object()},
            {"breakpoints", breakpoints.is_array() || breakpoints.is_object() ? breakpoints : nlohmann::json::array()},
            {"watches", watches}};
}

Session Session::fromJson(const Json& json)
{
    Session session;
    if (!json.is_object())
        return session;
    try {
        for (const Json& f : json.value("files", Json::array()))
            session.files.push_back({f.value("path", ""), f.value("caret", std::size_t(0)), f.value("scroll", 0.f),
                                     f.value("group", 0)});
        session.active = json.value("active", std::vector<std::string>{""});
        session.activeGroup = json.value("activeGroup", 0);
        session.groups = std::clamp(json.value("groups", 1), 1, 2);
        session.expandedFolders = json.value("expandedFolders", std::vector<std::string>{});
        session.recentFiles = json.value("recentFiles", std::vector<std::string>{});
        session.projectWidth = json.value("projectWidth", 280.f);
        session.splitRatio = std::clamp(json.value("splitRatio", 0.5f), 0.1f, 0.9f);
        session.projectVisible = json.value("projectVisible", true);
        if (json.contains("toolWindows") && json["toolWindows"].is_object())
            session.toolWindows = json["toolWindows"];
        session.cmakeProfile = json.value("cmakeProfile", std::string());
        session.jdk = json.value("jdk", std::string());
        session.trusted = json.value("trusted", false);
        if (json.contains("recentLocations") && json["recentLocations"].is_array())
            session.recentLocations = json["recentLocations"];
        if (const auto it = json.find("gitAllowedCommands"); it != json.end()) {
            if (it->is_string())
                session.gitAllowedCommands = {it->get<std::string>()};
            else if (it->is_array())
                for (const Json& f : *it)
                    if (f.is_string())
                        session.gitAllowedCommands.push_back(f.get<std::string>());
        }
        session.buildTarget = json.value("buildTarget", std::string());
        if (json.contains("runConfigurations") && json["runConfigurations"].is_array())
            session.runConfigurations = json["runConfigurations"];
        session.runConfiguration = json.value("runConfiguration", std::string());
        if (json.contains("javaRun") && json["javaRun"].is_object())
            session.javaRun = json["javaRun"];
        if (json.contains("breakpoints") && (json["breakpoints"].is_array() || json["breakpoints"].is_object()))
            session.breakpoints = json["breakpoints"];
        if (json.contains("watches") && json["watches"].is_array())
            for (const Json& w : json["watches"])
                if (w.is_string() && !w.get<std::string>().empty())
                    session.watches.push_back(w.get<std::string>());
    } catch (const Json::exception&) {
        return Session{};
    }
    if (session.active.empty())
        session.active = {""};
    return session;
}

fs::path sessionFileFor(const fs::path& dataDir, const fs::path& project)
{
    const fs::path absolute = fs::absolute(project).lexically_normal();
    std::string name = absolute.filename().string();
    if (name.empty())
        name = absolute.parent_path().filename().string();
    return dataDir / "projects" / (name + "-" + hashText(absolute.generic_string())) / "session.json";
}

Session loadSession(const fs::path& file) { return Session::fromJson(readJson(file)); }

bool saveSession(const fs::path& file, const Session& session)
{
    return writeFileAtomically(file, session.toJson().dump(2) + "\n");
}

} // namespace cm
