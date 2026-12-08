#pragma once

// A code extension's tool window: its markup (ext/PanelMarkup) made into kit components, again each time its data
// changes. What the user does in it (a click, typing, a checkbox) goes back to the extension as a panel event.
//
// A field keeps what's being typed in it through a new render, and the keyboard focus, unless the extension changed
// its value itself.

#include "ext/PanelMarkup.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace Rml {
class Element;
}

namespace cm {

class ExtensionPanel {
public:
    /** [name] from an element's on-* attribute, with its value; [merge] for typing, which can be merged */
    using Send = std::function<void(const std::string& name, const std::string& value, bool merge)>;

    ExtensionPanel(Rml::Element* content, Send send);

    /** New markup and data; an error (too many elements), with nothing changed */
    std::string set(std::shared_ptr<const PanelNode> markup, nlohmann::json data);
    /** New data for the markup it has; an error if it has none */
    std::string update(nlohmann::json data);
    /** A message in place of the markup (the extension is starting, or stopped), which goes until set() */
    void showMessage(const std::string& title, const std::string& text);
    bool hasMarkup() const { return markup_ != nullptr; }
    /** What it shows, as rendered: for tests */
    const PanelElement& rendered() const { return rendered_; }
    Rml::Element* root() const { return root_; }

private:
    void build(const PanelElement& element, Rml::Element* parent);
    void clear();

    Rml::Element* root_ = nullptr;
    Send send_;
    std::shared_ptr<const PanelNode> markup_;
    nlohmann::json data_;
    PanelElement rendered_;
    /** Each field's value as the last render set it, by name: typing kept unless the extension changes it */
    std::map<std::string, std::string> fieldValues_;
};

} // namespace cm
