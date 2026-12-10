#pragma once

// Tool windows: Project, Find, Notifications and, in later phases, Structure, Problems, Run, Debug, Terminal, and
// extensions' own. Each registers once with an id, a title, an icon, a default place and a factory for its content.
//
// There are three places, each a panel with at most one window showing:
//   - Left: the panel left of the editors. Its buttons are the top group of the bar down the left edge.
//   - Bottom: the panel under the editors. Its buttons are the bottom group of the left bar.
//   - Right: the panel right of the editors. Its buttons are on the bar down the right edge.
// A button shows or hides its window; dragging it to another group, or "Move to" in its menu, moves the window.
// The layout (where each window is, which are open, the panels' sizes) is saved with the project's session.

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
}
namespace Rml {
class Element;
class ElementDocument;
class Event;
} // namespace Rml

namespace cm {

class Tooltips;

enum class Dock { Left, Bottom, Right };

const char* dockName(Dock dock);

/** A button in a tool window's header */
struct ToolAction {
    std::string icon;
    std::string label;
    std::function<void()> run;
};

struct ToolWindowSpec {
    std::string id;
    std::string title;
    /** A kit icon name ("folder") or a full source ("codeman://icons/terminal.svg") */
    std::string icon;
    Dock dock = Dock::Left;
    /** The command that shows it, for the shortcut in its tooltip */
    std::string command;
    /** Fills in the window's content element, once, when it's added */
    std::function<void(Rml::Element* content)> create;
    /** Puts the keyboard focus in the window (its list, say) */
    std::function<void()> focus;
    std::vector<ToolAction> actions;
    /** Views the header's title switches between ("Project", "Open Files"), and the current one */
    std::vector<std::string> views;
    std::function<std::string()> view;
    std::function<void(const std::string&)> setView;
    /** Shown again when the project reopens, if it was showing when it closed */
    bool restore = true;
};

class ToolWindows {
public:
    ToolWindows(tmui::App& app, Tooltips& tooltips, Rml::ElementDocument* document);
    ~ToolWindows();

    /** Adds a window in its default place. Call load() after adding them all */
    void add(ToolWindowSpec spec);
    bool has(const std::string& id) const { return windows_.count(id) > 0; }
    std::vector<std::string> ids() const;
    const ToolWindowSpec* spec(const std::string& id) const;
    Rml::Element* content(const std::string& id) const;

    bool visible(const std::string& id) const;
    /** The keyboard focus is somewhere in the window */
    bool focused(const std::string& id) const;
    void show(const std::string& id, bool focus = true);
    void hide(const std::string& id);
    /** For its button: hidden shows it, shown hides it */
    void toggle(const std::string& id);
    /** For its shortcut, as in IntelliJ: hidden shows and focuses it, shown focuses it, focused hides it */
    void activate(const std::string& id);
    void hideAll();

    Dock dock(const std::string& id) const;
    /** Moves the window to [dock] at [index] among its buttons (-1: the end) */
    void moveTo(const std::string& id, Dock dock, int index = -1);
    /** Takes the button off its bar; the window still opens by its shortcut and from the View menu */
    void removeFromBar(const std::string& id);
    bool onBar(const std::string& id) const;
    /** Puts every button back */
    void restoreButtons();
    /**
     * Whether the window applies to the open project (no CMake window without a CMake or make project, say). One that
     * doesn't has no button and is hidden; this isn't saved, and doesn't change what the user took off the bar
     */
    void setAvailable(const std::string& id, bool available);
    bool available(const std::string& id) const;
    /** A dot on the window's button, for something new in it */
    void setBadge(const std::string& id, bool badge);
    /** Renames the window (its header and its button's tooltip): "Gradle" or "Maven" for the build tool's */
    void setTitle(const std::string& id, const std::string& title);
    /** Replaces the views its header switches between (a project's CMake profiles); the header shows them at once */
    void setViews(const std::string& id, std::vector<std::string> views);

    /** A panel's width (left, right) or height (bottom), in dp */
    float size(Dock dock) const { return docks_[int(dock)].size; }
    void setSize(Dock dock, float size);

    nlohmann::json save() const;
    /** Restores a saved layout; null puts every window back in its default place, all hidden */
    void load(const nlohmann::json& json);

    /** The shortcut text for a command, for tooltips */
    std::function<std::string(const std::string& command)> shortcutText;
    /** Focus goes back to the editor after hiding the focused window */
    std::function<void()> onFocusEditor;
    /** After the layout changed (shown, hidden, moved, resized) */
    std::function<void()> onChange;

private:
    struct Window {
        ToolWindowSpec spec;
        Rml::Element* content = nullptr;
        Rml::Element* button = nullptr;
        Dock dock = Dock::Left;
        int order = 0;
        bool onBar = true;
        bool available = true;
        bool badge = false;
    };
    struct Panel {
        Rml::Element* root = nullptr;
        Rml::Element* header = nullptr;
        Rml::Element* body = nullptr;
        Rml::Element* splitter = nullptr;
        std::string active;
        bool visible = false;
        float size = 280.f;
    };

    Window* find(const std::string& id);
    const Window* find(const std::string& id) const;
    std::vector<Window*> inDock(Dock dock);
    void renumber(Dock dock);
    void setPanelVisible(Dock dock, bool visible);
    void applySize(Dock dock);
    void renderHeader(Dock dock);
    void renderBars();
    Rml::Element* group(Dock dock) const;
    void buttonMenu(const std::string& id, Rml::Element* anchor);
    void dragTo(const std::string& id, float x, float y, bool drop);
    void changed();

    tmui::App& app_;
    Tooltips& tooltips_;
    Rml::ElementDocument* document_;
    std::map<std::string, std::unique_ptr<Window>> windows_;
    int added_ = 0;
    Panel docks_[3];
    Rml::Element* groups_[3] = {};
    // A button being dragged, and where the press started
    std::string dragging_;
    float dragX_ = 0.f, dragY_ = 0.f;
    bool dragMoved_ = false;
    /** Listeners outlive this (the document goes last): they check it first */
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
    /** listen(), but the handler doesn't run once this is gone */
    void on(Rml::Element* element, int event, std::function<void(Rml::Event&)> handler);
};

} // namespace cm
