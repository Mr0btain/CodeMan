#pragma once

// The editors: one or two groups side by side, each a strip of tabs over the open editor. A file is open in at most
// one tab (Phase 2 shares a document between views); opening it again goes to that tab.
//
// Like IntelliJ, CodeMan saves rather than asks: closing a tab, the project or the app writes its changes.

#include "ui/EditorElement.hpp"

#include <tmui/theme/Types.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
}

namespace cm {

struct EditorTab {
    std::filesystem::path path;
    EditorElement* editor = nullptr;
    Rml::Element* tab = nullptr;
    bool bom = false;
    bool crlf = false;
    std::string language; // "C++" or "Plain text"
    std::uint64_t savedVersion = 0;
    std::filesystem::file_time_type modified{};
    bool shownDirty = false;

    bool dirty() const { return editor->buffer().version() != savedVersion; }
};

struct EditorSettings {
    int tabSize = 4;
    bool insertSpaces = true;
};

class EditorArea {
public:
    EditorArea(tmui::App& app, Rml::Element* host);

    /** Opens [path] (or goes to its tab). group -1 means the active one, groupCount() a new one on the right. Null if
     * it can't be read */
    EditorTab* open(const std::filesystem::path& path, int group = -1, bool focus = true);

    EditorTab* active() const;
    int activeGroup() const { return activeGroup_; }
    int groupCount() const { return int(groups_.size()); }
    std::vector<EditorTab*> tabs(int group) const;
    int activeIndex(int group) const { return groups_[std::size_t(group)]->active; }

    void activate(int group, int index, bool focus = true);
    void close(int group, int index);
    void closeActive();
    void closeAll();
    /** False (and a message) if it couldn't be written */
    bool save(EditorTab& tab);
    int saveAll();
    void cycle(int direction);
    /** Moves the active tab into a group on the right, making it if needed */
    void splitRight();
    /** Puts every tab back in one group */
    void unsplit();
    void focusActive();

    EditorTab* find(const std::filesystem::path& path, int* group = nullptr, int* index = nullptr) const;
    bool anyDirty() const;

    /** A file may have changed on disk: reload it if it isn't edited here */
    void checkDisk(const std::filesystem::path& path);
    /** A file or folder was renamed: tabs under it follow */
    void renamed(const std::filesystem::path& from, const std::filesystem::path& to);
    /** A file or folder was deleted: tabs under it close without saving */
    void deleted(const std::filesystem::path& path);

    void setColors(const tmui::Colors& colors);
    void setSettings(EditorSettings settings);
    float splitRatio() const { return ratio_; }
    void setSplitRatio(float ratio);

    /** After the active tab, its caret, its text or a tab's dirty state changed */
    std::function<void()> onStateChange;
    /** Something to tell the user ("Couldn't save main.cpp") */
    std::function<void(const std::string&)> onMessage;
    /** After a file was opened in a tab, for Recent Files */
    std::function<void(const std::filesystem::path&)> onOpened;
    /** After a tab was saved */
    std::function<void(const std::filesystem::path&)> onSaved;
    /** Hint text for the empty editor area (the shortcuts), one line each */
    std::vector<std::pair<std::string, std::string>> emptyHints;

private:
    struct Group {
        Rml::Element* root = nullptr;
        Rml::Element* strip = nullptr;
        Rml::Element* stack = nullptr;
        Rml::Element* empty = nullptr;
        std::vector<std::unique_ptr<EditorTab>> tabs;
        int active = -1;
    };

    Group& addGroup();
    void removeGroup(int group);
    void layoutGroups();
    void renderTab(EditorTab& tab);
    void renderTabs();
    void renderEmpty(Group& group);
    void locate(const EditorTab* tab, int& group, int& index) const;
    void applyTo(EditorTab& tab);
    void stateChanged();
    void message(const std::string& text);

    tmui::App& app_;
    Rml::Element* host_;
    Rml::Element* splitter_ = nullptr;
    std::vector<std::unique_ptr<Group>> groups_;
    int activeGroup_ = 0;
    float ratio_ = 0.5f;
    tmui::Colors colors_{};
    bool haveColors_ = false;
    EditorSettings settings_;
};

/** "C++" for C and C++ sources and headers, else "Plain text" */
std::string languageOf(const std::filesystem::path& path);

} // namespace cm
