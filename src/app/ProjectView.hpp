#pragma once

// The Project tool window: the project's files as a tree, on a lazy list so big projects scroll smoothly. Click
// selects, double click or Enter opens; the arrows move and open and close folders like IntelliJ; the context menu
// makes, renames and deletes files.

#include "project/FileTree.hpp"

#include <tmui/components/Data.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <set>

namespace tmui {
class App;
}
namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class ProjectView {
public:
    /** [panel] holds the header and the list */
    ProjectView(tmui::App& app, Rml::Element* panel);

    void setRoot(const std::filesystem::path& root, Excludes excludes);
    void clear();
    FileTree* tree() { return tree_.get(); }

    /** Selects [path], opening the folders down to it and scrolling to it */
    bool reveal(const std::filesystem::path& path);
    /** After changes on disk */
    void refresh(const std::set<std::filesystem::path>& folders);
    void setExcludes(Excludes excludes);
    void focus();
    /** Closes every folder but the project's own */
    void collapseAll();
    /** The selected file or folder, or empty */
    std::filesystem::path selected() const;

    /** A file to open (double click, Enter) */
    std::function<void(const std::filesystem::path&)> onOpen;
    /** After a file or folder was renamed here */
    std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> onRenamed;
    /** After a file or folder was deleted here */
    std::function<void(const std::filesystem::path&)> onDeleted;
    std::function<void(const std::string&)> onMessage;
    /** A class for a row's name (its color), by path: the file's git change */
    std::function<std::string(const std::filesystem::path&)> nameClass;
    /** Draws the rows again (the classes changed) */
    void restyle();

    /** For the File menu: new file or folder in the selected folder (or the selected file's) */
    void newFile();
    void newFolder();
    void renameSelected();
    void deleteSelected();

private:
    void update();
    void render(Rml::Element* row, std::size_t index);
    void select(int index, bool scroll = true);
    void activate(int index);
    void toggle(int index);
    bool onKey(Rml::Event& event);
    void onMouse(Rml::Event& event);
    int rowAtEvent(Rml::Event& event) const;
    void contextMenu(int index, Rml::Element* anchor);
    std::filesystem::path targetFolder() const;
    void create(bool folder);

    /** The row's element under [y] (the mouse's, in window px) as the rows are drawn now, or null */
    Rml::Element* rowElementAt(float y) const;

    tmui::App& app_;
    Rml::Element* panel_;
    Rml::Element* title_;
    tmui::LazyColumn list_;
    std::unique_ptr<FileTree> tree_;
    Excludes excludes_;
    int selected_ = -1;
    std::filesystem::path selectedPath_;
    /** Expires with the view, for work posted to a later frame */
    std::shared_ptr<char> alive_ = std::make_shared<char>();
};

} // namespace cm
