// Update checks (Phase 9, part 2): once a day, a little after starting, and whenever the user picks Help > Check for
// Updates, the release feed (kUpdateUrl) is asked for the newest release. A newer one is said once, with a button
// that opens its page in the browser; nothing is downloaded or installed. updates.check (the user's own setting)
// turns the daily check off.

#include "Workbench.hpp"

#include "project/JdkDownload.hpp"

#include <codeman/Version.hpp>
#include <tmui/App.hpp>
#include <tmui/Platform.hpp>

#include <ctime>

namespace cm {

namespace fs = std::filesystem;

void Workbench::setUpdateSource(const std::string& url, bool allowFile)
{
    updateUrl_ = url;
    updateAllowFile_ = allowFile;
}

void Workbench::checkForUpdates(bool asked)
{
    if (updateThread_.joinable())
        return;
    if (updateUrl_.empty()) {
        if (asked)
            message("This build of CodeMan has nowhere to check for updates.");
        return;
    }
    if (asked)
        status("Checking for updates…");
    updateCancel_ = std::make_shared<std::atomic<bool>>(false);
    updateThread_ = std::thread([this, url = updateUrl_, allowFile = updateAllowFile_, cancel = updateCancel_, asked,
                                 alive = std::weak_ptr<char>(alive_)] {
        std::string error;
        std::optional<std::string> text = fetchText(url, error, *cancel, allowFile);
        app_.post([this, alive, cancel, asked, text = std::move(text), error] {
            if (alive.expired() || *cancel)
                return;
            if (updateThread_.joinable())
                updateThread_.join();
            updateCancel_.reset();
            finishUpdateCheck(text, error, asked);
        });
    });
}

void Workbench::finishUpdateCheck(const std::optional<std::string>& text, const std::string& error, bool asked)
{
    if (!text) {
        // On its own, a failure says nothing and is tried at the next start
        if (asked)
            message("Couldn't check for updates: " + error);
        return;
    }
    const std::optional<Release> release = parseLatestRelease(*text, updateAllowFile_);
    if (!release) {
        if (asked)
            message("Couldn't check for updates: the answer had no release in it.");
        return;
    }
    const fs::path stateFile = dataDir_ / "updates.json";
    UpdateState state = UpdateState::load(stateFile);
    state.lastCheck = std::int64_t(std::time(nullptr));
    const bool newer = compareVersions(release->version, kVersion) > 0;
    availableUpdate_ = newer ? release : std::nullopt;
    if (newer && (asked || state.notified != release->version)) {
        state.notified = release->version;
        message("CodeMan " + release->version + " is out (this is " + kVersion + ").", "Download",
                [this, url = release->url] { app_.platform().openUrl(url); });
    } else if (asked && !newer) {
        message(std::string("CodeMan ") + kVersion + " is the newest version.");
    }
    state.save(stateFile);
}

} // namespace cm
