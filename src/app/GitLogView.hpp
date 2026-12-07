#pragma once

// The Git tool window's log: commits of every branch, newest first, with their branches and tags, and a filter.
// The selected commit's details on the right: its message, author, date and hash, and the files it changed.
//
// - Click or Up and Down select a commit; the details follow.
// - A double click or Enter on a changed file shows its diff (the commit's parent against the commit).
// - The filter matches the subject, the author, a hash's start, or a branch or tag name, in what's loaded.
// - "Load more" at the end loads the next page.

#include "vcs/Git.hpp"

#include <tmui/components/Inputs.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class GitLogView {
public:
    explicit GitLogView(Rml::Element* content);

    /** Replaces the list; [more] when there may be older commits to load. Keeps the selection if it's still there */
    void setCommits(std::vector<GitCommit> commits, bool more);
    /** Adds older commits to the end */
    void appendCommits(std::vector<GitCommit> commits, bool more);
    /** Shown in place of the log (no repository, git off) */
    void setNote(const std::string& note);
    /** The selected commit's message and files */
    void setDetails(const std::string& hash, const std::string& message, std::vector<GitCommitFile> files,
                    const std::filesystem::path& root);
    void setFilter(const std::string& filter);

    /** Selects the commit with [hash] (its start is enough), if loaded; false if it isn't */
    bool selectHash(const std::string& hash);
    const GitCommit* selected() const;
    /** Commits loaded, and shown after the filter: for tests */
    std::size_t count() const { return commits_.size(); }
    std::size_t shown() const { return shown_.size(); }
    const std::vector<GitCommitFile>& files() const { return files_; }
    void focus();

    std::function<void(const GitCommit&)> onSelect;
    std::function<void()> onMore;
    std::function<void(const GitCommit&, const GitCommitFile&)> onFileDiff;

private:
    void render();
    void renderDetails();
    void select(int shownIndex);
    void onKey(Rml::Event& event);
    bool matches(const GitCommit& commit) const;

    Rml::Element* list_ = nullptr;
    Rml::Element* details_ = nullptr;
    tmui::TextField filterField_;
    std::vector<GitCommit> commits_;
    /** Indexes into commits_ that pass the filter */
    std::vector<std::size_t> shown_;
    bool more_ = false;
    std::string note_;
    std::string filter_;
    std::string selectedHash_;
    // The details
    std::string detailsHash_;
    std::string message_;
    std::vector<GitCommitFile> files_;
    std::filesystem::path root_;
    int selectedFile_ = -1;
};

/** "Today 14:03", "Yesterday 09:12", "Mar 4", "Mar 4, 2025": a commit's time as the log shows it, [now] for tests */
std::string commitDate(std::int64_t time, std::int64_t now = 0);

} // namespace cm
