#pragma once

// Update checks (Phase 9, part 2): whether there's a newer CodeMan than this one. The answer comes from the
// release feed (GitHub's "latest release" for CodeMan's repository: a JSON object with tag_name and html_url). Nothing
// is downloaded or installed: the user is told, and the release's page opens in their browser if they want it.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace cm {

struct Release {
    /** "1.2.0", from the tag "v1.2.0" */
    std::string version;
    /** The release's page (https) */
    std::string url;
};

/**
 * The release in GitHub's answer for a repository's latest release. Null if [json] isn't one, if it's a draft or a
 * prerelease, if its tag isn't a version, or if its page isn't https (or file://, with [allowFile], for tests)
 */
std::optional<Release> parseLatestRelease(const std::string& json, bool allowFile = false);

/**
 * Compares two versions ("0.10.2" > "0.9.7"): numbers part by part, a missing part counting as 0. A version with
 * a suffix ("1.0.0-rc1") comes before the same version without one. Negative, zero or positive, as strcmp
 */
int compareVersions(const std::string& a, const std::string& b);

/** What's remembered between starts, in <data folder>/updates.json */
struct UpdateState {
    /** When the feed last answered, in seconds since 1970; 0 for never */
    std::int64_t lastCheck = 0;
    /** The newest version the user was told about, so they're told once */
    std::string notified;

    static UpdateState load(const std::filesystem::path& file);
    void save(const std::filesystem::path& file) const;
};

/** Seconds between checks made on their own: one a day */
inline constexpr std::int64_t kUpdateInterval = 24 * 60 * 60;

/** Whether a check on its own is due at [now] (a clock set back counts as due) */
bool updateCheckDue(const UpdateState& state, std::int64_t now);

} // namespace cm
