#pragma once

// The Hierarchy tool window: call and type hierarchies from the language server, as in IntelliJ.
//
// - Call Hierarchy (Ctrl+Alt+H): the function at the caret, and its callers (or callees), each of which opens to its
//   own callers, and so on.
// - Type Hierarchy (Ctrl+H): the class at the caret, and its subtypes (or supertypes).
//
// The header switches between Callers, Callees, Subtypes and Supertypes for the same symbol. A node's children are
// asked for when it's first opened; a function that calls back into one above it is marked recursive and doesn't
// open. Clicking a row opens its place: for a caller, the first call in it; otherwise the symbol.
//
// Keys: Up and Down move, Right opens a node (or goes to its first child), Left closes it (or goes to its parent),
// Enter goes to the row's place.

#include "lsp/Hierarchy.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class EditorArea;
class LanguageServers;

class HierarchyView {
public:
    enum class Mode { Callers, Callees, Subtypes, Supertypes };
    static const std::vector<std::string>& modeNames();

    HierarchyView(tmui::App& app, Rml::Element* list, EditorArea& editors, LanguageServers& servers);
    ~HierarchyView();

    /** The call hierarchy of what's at the caret in the active tab, in the last call mode (callers at first) */
    void showCalls();
    /** The type hierarchy of what's at the caret, in the last type mode (subtypes at first) */
    void showTypes();

    Mode mode() const { return mode_; }
    std::string modeName() const;
    /** Shows the other direction for the same symbol; between calls and types, asks the server for it again */
    void setMode(const std::string& name);

    void focus();

    // For tests
    bool busy() const { return pending_ > 0; }
    struct Row {
        std::string name;
        int depth = 0;
        bool expanded = false;
        bool recursive = false;
    };
    /** The rows shown, in order */
    std::vector<Row> rows() const;
    /** Opens or closes the [index]th row shown */
    void toggle(int index);
    /** Goes to the [index]th row's place */
    void activate(int index);
    int selected() const { return selected_; }
    /** What the window says when there's no tree ("Looking for callers...", "Nothing to show") */
    const std::string& status() const { return status_; }

    /** Goes to [position] in [file]; [utf8] is the server's encoding */
    std::function<void(const std::filesystem::path& file, LspPosition position, bool utf8)> onOpen;
    std::function<void(const std::string&)> onMessage;

private:
    struct Node {
        HierarchyItem item;
        /** For a caller, its calls (in its file); for a callee, the calls to it (in the parent's file) */
        std::vector<LspRange> ranges;
        int parent = -1;
        int depth = 0;
        std::vector<int> children;
        bool loaded = false;
        bool loading = false;
        bool expanded = false;
        bool recursive = false;
    };

    static bool calls(Mode mode) { return mode == Mode::Callers || mode == Mode::Callees; }
    /** Asks the server for the item at [position] in [uri], then shows it in [mode] */
    void prepare(Mode mode, const std::string& serverId, const std::string& uri, LspPosition position, bool utf8);
    void setRoot(HierarchyItem item);
    void load(int node);
    void select(int row);
    /** The nodes shown, in order */
    std::vector<int> visible() const;
    void render();
    bool onKey(Rml::Event& event);
    std::function<void()> track();

    tmui::App& app_;
    Rml::Element* list_;
    EditorArea& editors_;
    LanguageServers& servers_;
    Mode mode_ = Mode::Callers;
    Mode lastCalls_ = Mode::Callers;
    Mode lastTypes_ = Mode::Subtypes;
    std::string serverId_;
    bool utf8_ = true;
    std::vector<Node> nodes_;
    /** Bumped for each new tree: answers for an older one are dropped */
    int generation_ = 0;
    int selected_ = -1;
    std::string status_;
    int pending_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
