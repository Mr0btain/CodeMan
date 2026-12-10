#pragma once

// The editors: one or two groups side by side, each a strip of tabs over the open editor. A file is open in at most
// one tab (Phase 2 shares a document between views); opening it again goes to that tab.
//
// Like IntelliJ, CodeMan saves rather than asks: closing a tab, the project or the app writes its changes.

#include "FindBar.hpp"
#include "core/TextFile.hpp"
#include "ui/EditorElement.hpp"

#include <tmui/theme/Types.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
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
    Encoding encoding = Encoding::Utf8;
    std::string language; // "C++", "CMake", "Plain text", ...
    /** The editor's undo state when last saved or loaded: equal means unmodified */
    std::uint64_t savedState = 0;
    std::filesystem::file_time_type modified{};
    bool shownDirty = false;
    /** The tab's RML as last drawn: drawn again only when it changes, so a press on it keeps its hover (and a drag can start) */
    std::string shownRml;
    /** Big enough that highlighting and soft wrap are off */
    bool largeFile = false;

    bool dirty() const { return editor->model().stateId() != savedState; }
};

struct EditorSettings {
    int tabSize = 4;
    bool insertSpaces = true;
    bool softWrap = false;
    /** Files soft-wrapped even when softWrap is off ("*.md") */
    std::vector<std::string> softWrapFiles;
    /** Past this size a file opens without highlighting or soft wrap */
    std::uintmax_t largeFileBytes = 20u << 20;
    /** Past this, read-only */
    std::uintmax_t readOnlyBytes = 200u << 20;
    /** How the uses of the symbol at the caret are marked */
    EditorElement::OccurrenceStyle occurrences;
    EditorElement::Display display;
    /** The font family's name as loaded (empty: the kit's), its size in dp and line height (0: the kit's) */
    std::string fontFamily;
    float fontSize = 0;
    float lineHeight = 0;
    bool autoClose = true;
    /** On save: trailing spaces and tabs go, and the file ends with a line break */
    bool trimTrailingWhitespace = false;
    bool finalNewline = false;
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
    /** Moves a tab within its group, from [from] to [to]; the strip and the active tab follow */
    void moveTab(int group, int from, int to);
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

    /** A file may have changed on disk: reload it if it isn't edited here, else ask through onConflict */
    void checkDisk(const std::filesystem::path& path);
    /** Reads the tab's file again, as an undoable edit; [encoding] reads it in that encoding instead */
    bool reload(EditorTab& tab, std::optional<Encoding> encoding = std::nullopt);
    /** Saves the tab in another encoding */
    bool convertEncoding(EditorTab& tab, Encoding encoding);
    /** Changes every line break to "\r\n" or "\n" (undoable) */
    void setLineEnding(EditorTab& tab, bool crlf);
    void setSoftWrap(EditorTab& tab, bool wrap);
    void setReadOnly(EditorTab& tab, bool readOnly);
    /** The find bar over the active group */
    FindBar& findBar();
    /** When the text last changed in any editor, for saving after a pause */
    std::chrono::steady_clock::time_point lastEdit() const { return lastEdit_; }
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
    /** Every editor's keydowns go here first; true when a command ran */
    std::function<bool(Rml::Event&)> onShortcut;
    // For language servers: a tab's life, and each change to its text
    std::function<void(EditorTab&)> onTabOpened;
    /** Before the tab goes */
    std::function<void(EditorTab&)> onTabClosing;
    std::function<void(EditorTab&, const std::filesystem::path& from)> onTabRenamed;
    std::function<void(EditorTab&, const TextChange&)> onTextChange;
    /** The text was replaced without changes to follow (reloaded from disk): send it all again */
    std::function<void(EditorTab&)> onTextReset;
    /** Ctrl+click in a tab's text; true if it did something */
    std::function<bool(EditorTab&, std::size_t offset)> onModifierClick;
    /** A tab's syntax tree was brought up to date (for the Structure window) */
    std::function<void(EditorTab&)> onSyntaxUpdated;
    /** A file edited here changed on disk too */
    std::function<void(EditorTab&)> onConflict;
    /** A class for a tab's name (its color), by path: the file's git change */
    std::function<std::string(const std::filesystem::path&)> nameClass;
    /** Draws every tab again (nameClass changed) */
    void restyleTabs() { renderTabs(); }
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
        std::unique_ptr<FindBar> find;
    };

    Group& addGroup();
    void removeGroup(int group);
    void layoutGroups();
    void renderTab(EditorTab& tab);
    void renderTabs();
    void renderEmpty(Group& group);
    void locate(const EditorTab* tab, int& group, int& index) const;
    void applyTo(EditorTab& tab);
    void startSyntax(EditorTab& tab);
    void attachFind(Group& group);
    void stateChanged();
    /** Trims trailing whitespace and adds the final line break, as the settings say */
    void tidyBeforeSave(EditorTab& tab);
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
    std::chrono::steady_clock::time_point lastEdit_{};
};

/** The language of a file by its name: "C++" for C and C++ sources and headers, "CMake", "Java", ..., or "Plain text" */
std::string languageOf(const std::filesystem::path& path);

} // namespace cm
