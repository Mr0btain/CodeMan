#pragma once

// The Structure tool window: the active file's outline (namespaces, classes, functions, fields, CMake targets), from
// its pack's outline query. Indented by nesting; clicking an item puts the caret on its name. The item holding the
// caret is selected as the caret moves.

#include "syntax/Syntax.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

struct EditorTab;

class StructureView {
public:
    explicit StructureView(Rml::Element* list);

    /** Shows [tab]'s outline (null: no file). Only renders again if the tab changed, or [refresh] (its tree did) */
    void show(const EditorTab* tab, bool refresh = false);
    /** Selects the innermost item holding [offset] */
    void select(std::size_t offset);
    std::size_t itemCount() const { return items_.size(); }
    const std::vector<OutlineItem>& items() const { return items_; }
    /** The selected item's index, or -1 */
    int selected() const { return selected_; }

    /** An item was clicked: go to [offset] in the shown file */
    std::function<void(std::size_t offset)> onJump;

private:
    void render(const std::string& empty);

    Rml::Element* list_;
    std::vector<OutlineItem> items_;
    std::vector<Rml::Element*> rows_;
    int selected_ = -1;
    // What was rendered last
    const EditorTab* tab_ = nullptr;
    const void* syntax_ = nullptr;
    // Whether items_ came from a syntax tree; before the first parse they can't
    bool fromTree_ = false;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
