#pragma once

// A code extension's tool window, as markup and data. The markup is CodeMan's own small vocabulary, not RML: each
// element is a kit component (a button, a field, a row of a list) or a layout, so a window looks and behaves like the
// rest of the app, and an extension can't put anything over the app's own UI or load files through it.
//
//   <column>
//     <text style="title">{{title}}</text>
//     <field name="query" placeholder="Filter" value="{{query}}" on-change="filter"/>
//     <for each="file in files">
//       <item title="{{file.name}}" detail="{{file.folder}}" on-click="open" value="{{file.path}}"/>
//     </for>
//     <if not="files"><text tone="muted">Nothing found</text></if>
//   </column>
//
// The data is a JSON object. "{{path}}" in text or an attribute is the value at that path ("file.name", "files.0"):
// the loop variables of the <for>s it's in first, then the data. <for each="x in path"> repeats its children for
// each item of an array (with "index" for the item's place), <if test="path"> or <if not="path"> keeps them or not.
//
// Parsing checks the markup once (an error says where); rendering makes it into elements with nothing left to
// work out: attributes filled in, loops and conditions gone. The app turns those into kit components. No UI here.

#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cm {

/** An element of the markup as written: attributes still with their "{{...}}" */
struct PanelNode {
    /** Empty for text */
    std::string tag;
    std::map<std::string, std::string> attributes;
    std::string text;
    std::vector<PanelNode> children;
    /** Where it starts in the markup, for errors */
    int line = 1;
};

/** An element ready to show: one of the components, its attributes filled in */
struct PanelElement {
    std::string tag;
    std::map<std::string, std::string> attributes;
    /** For text, button, notice and badge: what they say */
    std::string text;
    std::vector<PanelElement> children;

    /** An attribute, or [fallback] */
    std::string attr(const std::string& name, const std::string& fallback = {}) const
    {
        const auto it = attributes.find(name);
        return it == attributes.end() ? fallback : it->second;
    }
};

struct PanelLimits {
    std::size_t markupBytes = 256 * 1024;
    int depth = 32;
    /** Elements after the loops are done */
    std::size_t elements = 5000;
    /** Nodes visited while rendering, each loop's turns included: loops of nothing are work too */
    std::size_t steps = 200000;
    /** Text and attribute values filled in, in all */
    std::size_t outputBytes = 8 * 1024 * 1024;
};

/** Parses [markup] into [root] (a column holding what it says); an error ("line 3: ..."), or empty */
std::string parsePanel(const std::string& markup, PanelNode& root, const PanelLimits& limits = {});

/** Fills [root] in with [data]; an error, or empty with [out] set */
std::string renderPanel(const PanelNode& root, const nlohmann::json& data, PanelElement& out,
                        const PanelLimits& limits = {});

/** The elements there are, for the docs and errors */
const std::vector<std::string>& panelTags();

} // namespace cm
