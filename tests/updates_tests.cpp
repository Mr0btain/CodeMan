#include "core/Updates.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;

TEST_SUITE("updates") {

TEST_CASE("the latest release, from GitHub's answer")
{
    const auto release = cm::parseLatestRelease(
        R"({"tag_name": "v0.2.0", "html_url": "https://github.com/Mr0btain/CodeMan/releases/tag/v0.2.0",
            "draft": false, "prerelease": false, "name": "CodeMan 0.2.0", "assets": []})");
    REQUIRE(release);
    CHECK(release->version == "0.2.0");
    CHECK(release->url == "https://github.com/Mr0btain/CodeMan/releases/tag/v0.2.0");
    CHECK(cm::parseLatestRelease(R"({"tag_name": "1.0", "html_url": "https://example.com/r"})")->version == "1.0");
    CHECK(cm::parseLatestRelease(R"({"tag_name": "v1.0.0-rc1", "html_url": "https://example.com/r"})")->version == "1.0.0-rc1");

    // Not a release to tell anyone about
    CHECK_FALSE(cm::parseLatestRelease("not json"));
    CHECK_FALSE(cm::parseLatestRelease("[]"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"message": "Not Found"})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "v2.0", "html_url": "https://e.com", "draft": true})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "v2.0", "html_url": "https://e.com", "prerelease": true})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "nightly", "html_url": "https://e.com"})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "v2.0 <b>now</b>", "html_url": "https://e.com"})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": 2, "html_url": "https://e.com"})"));
    // Its page is opened in the browser: https only
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "v2.0", "html_url": "http://e.com"})"));
    CHECK_FALSE(cm::parseLatestRelease(R"({"tag_name": "v2.0", "html_url": "file:///etc/passwd"})"));
    CHECK(cm::parseLatestRelease(R"({"tag_name": "v2.0", "html_url": "file:///tmp/r.html"})", true));
}

TEST_CASE("versions compare by their numbers")
{
    CHECK(cm::compareVersions("0.2.0", "0.1.0") > 0);
    CHECK(cm::compareVersions("0.10.0", "0.9.9") > 0);
    CHECK(cm::compareVersions("1.0", "1.0.0") == 0);
    CHECK(cm::compareVersions("1.0.1", "1.0") > 0);
    CHECK(cm::compareVersions("0.1.0", "0.1.0") == 0);
    CHECK(cm::compareVersions("1.0.0-rc1", "1.0.0") < 0);
    CHECK(cm::compareVersions("1.0.0-rc2", "1.0.0-rc1") > 0);
    CHECK(cm::compareVersions("1.0.1-rc1", "1.0.0") > 0);
    CHECK(cm::compareVersions("garbage", "0.1") < 0);
}

TEST_CASE("what's remembered between checks")
{
    TempDir dir;
    const fs::path file = dir.path / "data/updates.json";
    cm::UpdateState none = cm::UpdateState::load(file);
    CHECK(none.lastCheck == 0);
    CHECK(none.notified.empty());
    CHECK(cm::updateCheckDue(none, 1'800'000'000));

    cm::UpdateState state{.lastCheck = 1'800'000'000, .notified = "0.2.0"};
    state.save(file);
    const cm::UpdateState loaded = cm::UpdateState::load(file);
    CHECK(loaded.lastCheck == 1'800'000'000);
    CHECK(loaded.notified == "0.2.0");
    CHECK_FALSE(cm::updateCheckDue(loaded, 1'800'000'000 + 3600));
    CHECK(cm::updateCheckDue(loaded, 1'800'000'000 + cm::kUpdateInterval));
    CHECK(cm::updateCheckDue(loaded, 1'700'000'000)); // the clock went back
}

}
