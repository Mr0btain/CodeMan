#pragma once

// The Gradle or Maven tool window: the build's tasks (Gradle) or lifecycle phases (Maven), by group. A double click
// or Enter runs one in the Build window; Up and Down move. A note takes the list's place, or sits above it, with an
// action (Trust Project) when there's one.

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class JavaBuildView {
public:
    struct Item {
        std::string name;
        std::string description;
        std::string group;
    };

    explicit JavaBuildView(Rml::Element* content);

    /** Shows [items]; [note] goes above them (or alone, with none), [action] is its button's text (empty: none) */
    void show(std::vector<Item> items, const std::string& note = {}, const std::string& action = {});
    const std::vector<Item>& items() const { return items_; }
    const std::string& note() const { return note_; }
    const std::string& action() const { return action_; }
    void focus();

    /** An item is run */
    std::function<void(const std::string& name)> onRun;
    /** The note's action */
    std::function<void()> onAction;

private:
    void render();
    void select(int index);
    void onKey(Rml::Event& event);

    Rml::Element* list_ = nullptr;
    std::vector<Item> items_;
    std::string note_, action_;
    int selected_ = -1;
};

} // namespace cm
