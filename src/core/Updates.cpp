#include "core/Updates.hpp"

#include "core/Settings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace cm {

namespace {

/** "1.2.3-rc1" as {1, 2, 3} and "-rc1"; null if it doesn't start with a number */
std::optional<std::pair<std::vector<long>, std::string>> splitVersion(const std::string& version)
{
    std::vector<long> numbers;
    std::size_t i = 0;
    while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i]))) {
        long n = 0;
        std::size_t digits = 0;
        while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i]))) {
            if (++digits > 9)
                return std::nullopt;
            n = n * 10 + (version[i++] - '0');
        }
        numbers.push_back(n);
        if (i < version.size() && version[i] == '.' && i + 1 < version.size() &&
            std::isdigit(static_cast<unsigned char>(version[i + 1])))
            ++i;
        else
            break;
    }
    if (numbers.empty())
        return std::nullopt;
    return std::pair{numbers, version.substr(i)};
}

} // namespace

std::optional<Release> parseLatestRelease(const std::string& json, bool allowFile)
{
    const Json release = Json::parse(json, nullptr, false);
    if (!release.is_object())
        return std::nullopt;
    if (release.value("draft", false) || release.value("prerelease", false))
        return std::nullopt;
    const Json& tag = release.contains("tag_name") ? release["tag_name"] : Json();
    const Json& page = release.contains("html_url") ? release["html_url"] : Json();
    if (!tag.is_string() || !page.is_string())
        return std::nullopt;
    Release result;
    result.version = tag.get<std::string>();
    if (!result.version.empty() && (result.version[0] == 'v' || result.version[0] == 'V'))
        result.version.erase(0, 1);
    // Only a plain version: it's shown to the user, and compared
    const auto parts = splitVersion(result.version);
    if (!parts || result.version.size() > 64)
        return std::nullopt;
    for (char c : parts->second)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.' && c != '+')
            return std::nullopt;
    result.url = page.get<std::string>();
    if (result.url.rfind("https://", 0) != 0 && !(allowFile && result.url.rfind("file://", 0) == 0))
        return std::nullopt;
    return result;
}

int compareVersions(const std::string& a, const std::string& b)
{
    const auto left = splitVersion(a);
    const auto right = splitVersion(b);
    if (!left || !right)
        return left ? 1 : right ? -1 : 0;
    const std::size_t n = std::max(left->first.size(), right->first.size());
    for (std::size_t i = 0; i < n; ++i) {
        const long x = i < left->first.size() ? left->first[i] : 0;
        const long y = i < right->first.size() ? right->first[i] : 0;
        if (x != y)
            return x < y ? -1 : 1;
    }
    // 1.0.0-rc1 < 1.0.0; two suffixes in text order
    const std::string& s = left->second;
    const std::string& t = right->second;
    if (s.empty() != t.empty())
        return s.empty() ? 1 : -1;
    return s.compare(t) < 0 ? -1 : s == t ? 0 : 1;
}

UpdateState UpdateState::load(const fs::path& file)
{
    UpdateState state;
    std::ifstream in(file, std::ios::binary);
    const Json json = Json::parse(std::string(std::istreambuf_iterator<char>(in), {}), nullptr, false);
    if (!json.is_object())
        return state;
    if (json.contains("lastCheck") && json["lastCheck"].is_number_integer())
        state.lastCheck = json["lastCheck"].get<std::int64_t>();
    if (json.contains("notified") && json["notified"].is_string())
        state.notified = json["notified"].get<std::string>();
    return state;
}

void UpdateState::save(const fs::path& file) const
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    writeFileAtomically(file, Json{{"lastCheck", lastCheck}, {"notified", notified}}.dump(2) + "\n");
}

bool updateCheckDue(const UpdateState& state, std::int64_t now)
{
    return now < state.lastCheck || now - state.lastCheck >= kUpdateInterval;
}

} // namespace cm
