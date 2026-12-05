#pragma once

// Changing code with a language server's help, as in IntelliJ:
//
// - Rename (Shift+F6): asks for the new name, then renames it everywhere the server knows of.
// - Find Usages (Alt+F7): the references, in the Find tool window, grouped by file.
// - Reformat Code (Ctrl+Alt+L): the file, or the selection when there is one.
// - Show Context Actions (Alt+Enter): quick fixes for the problems on the line, then refactorings, in a menu at the
//   caret.
// - Switch Header/Source: the server's answer (clangd knows), or a file with the same name beside it.
//
// Edits from servers (here, and when a server asks with workspace/applyEdit) change open files in their editors, as
// one undo step per file, and are left for you to save. Files that aren't open are changed on disk.

#include "lsp/WorkspaceEdit.hpp"
#include "project/FindInFiles.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
class ElementDocument;
} // namespace Rml

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class EditorArea;
class LanguageServers;
class Settings;
struct EditorTab;

class Refactoring {
public:
    Refactoring(tmui::App& app, Rml::ElementDocument* document, EditorArea& editors, LanguageServers& servers,
                Settings& settings);
    ~Refactoring();

    void rename();
    void findUsages();
    void reformat();
    void showActions();
    void switchHeaderSource();

    /** Renames what's at [offset] in [tab] to [newName], without asking */
    void renameTo(EditorTab& tab, std::size_t offset, const std::string& newName);
    /** Asks for the actions at the caret or selection of [tab]; [done] gets them on the UI thread */
    void requestActions(EditorTab& tab, std::function<void(std::vector<CodeAction>)> done);
    void runAction(EditorTab& tab, const CodeAction& action);

    struct Applied {
        bool ok = false;
        std::string error;
        std::size_t files = 0;
        std::size_t edits = 0;
    };
    /** Applies a WorkspaceEdit; [utf8] is the encoding of its server */
    Applied applyWorkspaceEdit(const nlohmann::json& edit, bool utf8);

    /** For tests: the server is still answering a rename, a reformat, usages or actions */
    bool busy() const { return pending_ > 0; }

    std::function<void(const std::string&)> onMessage;
    /** Opens a file (Switch Header/Source) */
    std::function<void(const std::filesystem::path&)> onOpen;
    /**
     * The open project's folder. Edits to files that aren't open are written only inside it: a server's edit can't
     * change a system header or anything else outside the project unseen
     */
    std::function<std::filesystem::path()> projectRoot;
    /** Shows usages in the Find tool window */
    std::function<void(const std::string& title, std::vector<FileMatches>)> onUsages;

private:
    void message(const std::string& text) const;
    void actionsMenu(EditorTab& tab, std::vector<CodeAction> actions);
    nlohmann::json positionParams(EditorTab& tab, std::size_t offset, bool utf8) const;
    /** Counts a request out; the returned function counts it back in */
    std::function<void()> track();

    tmui::App& app_;
    Rml::ElementDocument* document_;
    EditorArea& editors_;
    LanguageServers& servers_;
    Settings& settings_;
    Rml::Element* anchor_ = nullptr;
    int pending_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
