#pragma once

// The Commit tool window: what git status says, in three groups (Staged, Changes, Unversioned Files), and a box to
// write the commit message in, with Amend and Commit.
//
// - A row's + stages it and its − unstages it; each group's header stages or unstages the lot.
// - A double click or Enter shows the row's diff: a staged file's against HEAD, a changed one's against what's
//   staged. Space stages or unstages the selected row. Up and Down move.
// - Ctrl+Enter in the message commits. Commit needs a message, and something staged unless it amends.

#include "vcs/Git.hpp"

#include <tmui/components/Button.hpp>
#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class CommitView {
public:
    enum class Group { Staged, Changes, Unversioned };

    explicit CommitView(Rml::Element* content);

    /** Shows [status] of the repository at [root]; [note] replaces the lists when git isn't available */
    void show(const GitStatus& status, const std::filesystem::path& root, const std::string& note = {});
    std::string message() const;
    void setMessage(const std::string& message);
    bool amend() const;
    void setAmend(bool amend);
    /** A command runs: Commit waits */
    void setBusy(bool busy);
    /** The keyboard in the message box */
    void focus();
    /** Rows in [group]: for tests */
    std::size_t count(Group group) const;
    std::vector<std::filesystem::path> paths(Group group) const;
    bool canCommit() const;

    std::function<void(const std::vector<std::filesystem::path>&)> onStage;
    std::function<void(const std::vector<std::filesystem::path>&)> onUnstage;
    std::function<void(const std::string& message, bool amend)> onCommit;
    std::function<void(const std::filesystem::path& path, Group group)> onDiff;
    /** Amend was turned on or off */
    std::function<void(bool amend)> onAmend;

private:
    struct Entry {
        std::filesystem::path path;
        Group group = Group::Changes;
        /** cm-vcs-modified, ... */
        std::string tone;
        /** The letter git gives it: M, A, D, R, U */
        char letter = 'M';
    };

    void render();
    void updateButton();
    void onListKey(Rml::Event& event);
    void select(int index);
    void toggle(int index);

    Rml::Element* list_ = nullptr;
    tmui::TextField messageField_;
    tmui::Checkbox amendBox_;
    tmui::Button commitButton_;
    std::filesystem::path root_;
    std::vector<Entry> entries_;
    std::string note_;
    int selected_ = -1;
    bool busy_ = false;
};

} // namespace cm
