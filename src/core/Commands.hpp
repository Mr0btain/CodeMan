#pragma once

// Everything the user can do is a named command: menus, toolbar buttons, the keymap, the command palette and (later)
// extensions all run commands by id. A command can say when it's unavailable, so its menu item greys out and its
// shortcut falls through.

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct Command {
    /** Stable, dotted: "file.save", "view.splitRight". Settings and extensions refer to it */
    std::string id;
    /** For menus and the palette: "Save" */
    std::string title;
    /** Groups it in the palette: "File" */
    std::string category;
    std::function<void()> run;
    /** Null means always available */
    std::function<bool()> enabled;
    /** Kit icon name for menus, optional */
    std::string icon;
};

class CommandRegistry {
public:
    /** Adds a command, or replaces the one with the same id */
    void add(Command command);
    const Command* find(std::string_view id) const;
    /** Runs it if it exists and is enabled; returns whether it ran */
    bool run(std::string_view id) const;
    bool isEnabled(std::string_view id) const;
    const std::vector<Command>& all() const { return commands_; }

private:
    std::vector<Command> commands_;
};

/** How well [query] matches [text], for the palette and Go to File */
struct FuzzyMatch {
    bool matched = false;
    int score = 0;
    /** Byte offsets in [text] of the matched characters, for highlighting */
    std::vector<int> positions;
};

/**
 * Matches the query's characters in order, ignoring case. Scores favor matches at word starts ("sp" in
 * "Split Right"), after / and _ and ., at camelCase humps, runs of consecutive characters, and matches in a path's
 * file name over its folders
 */
FuzzyMatch fuzzyMatch(std::string_view query, std::string_view text);

} // namespace cm
