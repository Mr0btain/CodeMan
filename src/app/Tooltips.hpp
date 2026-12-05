#pragma once

// Tooltips: hover over an element for a moment and a small label shows beside it, with its name and shortcut. One
// label element for the whole window, placed next to whatever is hovered. The kit has no tooltips yet; when it gets
// them, this goes.

#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
class ElementDocument;
} // namespace Rml

namespace cm {

class Timers;

class Tooltips {
public:
    enum class Side { Right, Left, Below, Above };

    Tooltips(Timers& timers, Rml::ElementDocument* document);

    /** [text] is asked for when the tooltip shows, so shortcuts are current. Empty text shows nothing */
    void attach(Rml::Element* element, std::function<std::string()> text, Side side);
    void hide();
    /** The element the tooltip is shown for, or null */
    Rml::Element* shownFor() const { return shownFor_; }

private:
    void show(Rml::Element* element, const std::string& text, Side side);

    Timers& timers_;
    Rml::ElementDocument* document_;
    Rml::Element* label_ = nullptr;
    Rml::Element* shownFor_ = nullptr;
    int timer_ = 0;
    /** Listeners outlive this (the document's elements go last, sending mouseout as they do): they check it first */
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
