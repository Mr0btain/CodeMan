#pragma once

// Find and replace in a file, as a bar over the editor like IntelliJ's. Matches show as you type, in the text and on
// the scrollbar; Enter and Shift+Enter (or F3 and Shift+F3) go through them, Alt+Enter puts a caret on every one,
// Escape closes the bar. Replace changes the current match and moves on; Replace All is one undo step.

#include "core/Search.hpp"

#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
}
namespace Rml {
class Element;
}

namespace cm {

class EditorElement;

class FindBar {
public:
    /** Builds the bar, hidden, in [parent] before [before] */
    FindBar(tmui::App& app, Rml::Element* parent, Rml::Element* before);

    /** Shows the bar for [editor], with the selected text as the query, and focuses it */
    void open(EditorElement* editor, bool replace);
    void close(bool focusEditor = true);
    bool visible() const { return visible_; }
    /** The editor shown under the bar changed */
    void attach(EditorElement* editor);
    /** The editor's text changed: find again */
    void refresh();

    /** F3 and Shift+F3: works with the bar closed too, with the last query */
    void next() { step(1); }
    void previous() { step(-1); }
    void selectAll();
    void replaceCurrent();
    void replaceAll();

    const SearchQuery& query() const { return query_; }
    std::size_t matchCount() const { return matches_.size(); }
    /** For tests and the status bar: "3/12", "No results", or what's wrong with the pattern */
    std::string summary() const;
    /** Sets the query as if typed (tests) */
    void setQuery(const SearchQuery& query);
    void setReplacement(const std::string& text);

    std::function<void(const std::string&)> onMessage;

private:
    void build();
    void search(bool moveToNearest);
    void step(int direction);
    void showCount();
    void mark();

    tmui::App& app_;
    Rml::Element* root_ = nullptr;
    Rml::Element* replaceRow_ = nullptr;
    Rml::Element* count_ = nullptr;
    tmui::SearchField field_;
    tmui::TextField replaceField_;
    tmui::FilterChip caseChip_, wordsChip_, regexChip_;
    EditorElement* editor_ = nullptr;
    bool visible_ = false;
    bool replacing_ = false;

    SearchQuery query_;
    std::string replacement_;
    std::shared_ptr<const Matcher> matcher_;
    std::string error_;
    std::vector<MatchRange> matches_;
    std::size_t current_ = std::size_t(-1);
    /** The matches are for this text version */
    std::uint64_t searchedVersion_ = std::uint64_t(-1);
};

} // namespace cm
