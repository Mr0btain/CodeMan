#include "FindBar.hpp"

#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/components/Button.hpp>

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>

namespace cm {

using namespace Rml::Input;

namespace {

/** Highlights stop here; counting goes on */
constexpr std::size_t maxMatches = 100000;

Rml::Element* addDiv(Rml::Element* parent, const char* classes, Rml::Element* before = nullptr)
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    return before ? parent->InsertBefore(std::move(element), before) : parent->AppendChild(std::move(element));
}

} // namespace

FindBar::FindBar(tmui::App& app, Rml::Element* parent, Rml::Element* before) : app_(app)
{
    root_ = addDiv(parent, "cm-find cm-hidden", before);
    build();
}

void FindBar::build()
{
    Rml::Element* row = addDiv(root_, "cm-find-row");
    field_ = tmui::SearchField(row, {.placeholder = "Find", .size = tmui::Size::Small});
    field_.element()->SetClass("cm-find-field", true);
    field_.onChange([this](const std::string& text) {
        query_.pattern = text;
        search(true);
    });
    caseChip_ = tmui::FilterChip(row, "Aa");
    caseChip_.setAttribute("title", "Match case");
    caseChip_.onChange([this](bool on) {
        query_.matchCase = on;
        search(true);
    });
    wordsChip_ = tmui::FilterChip(row, "W");
    wordsChip_.onChange([this](bool on) {
        query_.wholeWords = on;
        search(true);
    });
    regexChip_ = tmui::FilterChip(row, ".*");
    regexChip_.onChange([this](bool on) {
        query_.regex = on;
        search(true);
    });
    count_ = addDiv(row, "cm-find-count tm-caption tm-muted");
    tmui::IconButton(row, "chevron-up", "Previous match (Shift+Enter)", {.size = tmui::Size::Small}).onClick([this] { step(-1); });
    tmui::IconButton(row, "chevron-down", "Next match (Enter)", {.size = tmui::Size::Small}).onClick([this] { step(1); });
    addDiv(row, "cm-spacer");
    tmui::IconButton(row, "x", "Close (Escape)", {.size = tmui::Size::Small}).onClick([this] { close(); });

    replaceRow_ = addDiv(root_, "cm-find-row cm-hidden");
    replaceField_ = tmui::TextField(replaceRow_, {.placeholder = "Replace", .size = tmui::Size::Small});
    replaceField_.element()->SetClass("cm-find-field", true);
    replaceField_.onChange([this](const std::string& text) { replacement_ = text; });
    tmui::Button(replaceRow_, "Replace", {.variant = tmui::Variant::Secondary, .size = tmui::Size::Small})
        .onClick([this] { replaceCurrent(); });
    tmui::Button(replaceRow_, "Replace All", {.variant = tmui::Variant::Secondary, .size = tmui::Size::Small})
        .onClick([this] { replaceAll(); });

    // Keys in the bar: Enter goes on, Shift+Enter back, Alt+Enter selects them all, Escape closes
    listen(root_, Rml::EventId::Keydown, [this](Rml::Event& event) {
        const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
        const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
        const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
        bool inReplace = false;
        for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
            inReplace = inReplace || e == replaceRow_;
        if (key == KI_RETURN || key == KI_NUMPADENTER) {
            if (alt)
                selectAll();
            else if (inReplace)
                replaceCurrent();
            else
                step(shift ? -1 : 1);
            event.StopPropagation();
        } else if (key == KI_ESCAPE) {
            close();
            event.StopPropagation();
        } else if (key == KI_F3) {
            step(shift ? -1 : 1);
            event.StopPropagation();
        }
    }, true);
}

void FindBar::open(EditorElement* editor, bool replace)
{
    attach(editor);
    replacing_ = replace;
    replaceRow_->SetClass("cm-hidden", !replace);
    root_->SetClass("cm-hidden", false);
    visible_ = true;
    // The selection becomes the query, when it's on one line
    if (editor_) {
        const std::string selected = editor_->model().primary().empty() ? std::string() : editor_->model().selectedText();
        if (!selected.empty() && selected.find('\n') == std::string::npos && selected.size() < 500) {
            query_.pattern = selected;
            if (query_.regex) {
                std::string escaped;
                for (char c : selected) {
                    if (std::string_view("\\^$.|?*+()[]{}").find(c) != std::string_view::npos)
                        escaped += '\\';
                    escaped += c;
                }
                query_.pattern = escaped;
            }
            field_.setValue(query_.pattern);
        }
    }
    field_.focus();
    search(false);
    // Select what's in the field, so typing replaces it
    if (auto* input = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(field_.input()))
        input->SetSelectionRange(0, int(query_.pattern.size()));
}

void FindBar::close(bool focusEditor)
{
    if (!visible_)
        return;
    visible_ = false;
    root_->SetClass("cm-hidden", true);
    if (editor_) {
        editor_->setSearchMatches({});
        if (focusEditor)
            editor_->focusEditor();
    }
}

void FindBar::attach(EditorElement* editor)
{
    if (editor_ == editor)
        return;
    if (editor_)
        editor_->setSearchMatches({});
    editor_ = editor;
    searchedVersion_ = std::uint64_t(-1);
    if (visible_)
        search(false);
}

void FindBar::refresh()
{
    if (visible_ && editor_ && editor_->buffer().version() != searchedVersion_)
        search(false);
}

void FindBar::setQuery(const SearchQuery& query)
{
    query_ = query;
    field_.setValue(query.pattern);
    caseChip_.setChecked(query.matchCase);
    wordsChip_.setChecked(query.wholeWords);
    regexChip_.setChecked(query.regex);
    search(true);
}

void FindBar::setReplacement(const std::string& text)
{
    replacement_ = text;
    replaceField_.setValue(text);
}

void FindBar::search(bool moveToNearest)
{
    matches_.clear();
    current_ = std::size_t(-1);
    error_.clear();
    matcher_.reset();
    if (!query_.pattern.empty())
        matcher_ = Matcher::compile(query_, &error_);
    if (editor_ && matcher_) {
        const std::string text = editor_->buffer().text();
        matches_ = matcher_->findAll(text, maxMatches);
        searchedVersion_ = editor_->buffer().version();
        // The current match: the one the selection is on, or the first after the caret
        const Selection& s = editor_->model().primary();
        auto at = std::lower_bound(matches_.begin(), matches_.end(), MatchRange{s.from(), 0});
        if (at == matches_.end())
            at = matches_.begin();
        if (at != matches_.end()) {
            current_ = std::size_t(at - matches_.begin());
            if (moveToNearest)
                editor_->select(at->first, at->second);
        }
    }
    mark();
}

void FindBar::mark()
{
    if (editor_)
        editor_->setSearchMatches(visible_ ? matches_ : std::vector<MatchRange>{}, current_);
    showCount();
}

void FindBar::step(int direction)
{
    if (!editor_)
        return;
    if (!matcher_ && !query_.pattern.empty())
        search(false);
    if (editor_->buffer().version() != searchedVersion_)
        search(false);
    if (matches_.empty()) {
        if (!query_.pattern.empty() && onMessage)
            onMessage(error_.empty() ? "\"" + query_.pattern + "\" not found" : error_);
        return;
    }
    const Selection& s = editor_->model().primary();
    std::size_t index;
    if (direction > 0) {
        // The first match starting after the selection's start (so the selected match is passed)
        auto it = std::upper_bound(matches_.begin(), matches_.end(), MatchRange{s.from(), std::size_t(-1)});
        index = it == matches_.end() ? 0 : std::size_t(it - matches_.begin());
        if (it == matches_.end() && onMessage)
            onMessage("Search went past the end, back at the top");
    } else {
        auto it = std::lower_bound(matches_.begin(), matches_.end(), MatchRange{s.from(), 0});
        index = it == matches_.begin() ? matches_.size() - 1 : std::size_t(it - matches_.begin()) - 1;
        if (it == matches_.begin() && onMessage)
            onMessage("Search went past the start, back at the bottom");
    }
    current_ = index;
    editor_->select(matches_[index].first, matches_[index].second);
    mark();
}

void FindBar::selectAll()
{
    if (!editor_ || matches_.empty())
        return;
    std::vector<Selection> all;
    for (const auto& [from, to] : matches_)
        all.push_back(Selection::range(from, to));
    editor_->model().setSelections(std::move(all), current_ < matches_.size() ? current_ : 0);
    close();
}

void FindBar::replaceCurrent()
{
    if (!editor_ || !matcher_ || editor_->readOnly())
        return;
    if (editor_->buffer().version() != searchedVersion_)
        search(false);
    const Selection& s = editor_->model().primary();
    // Replace only when the selection is a match; otherwise go to the next one first
    auto it = std::find(matches_.begin(), matches_.end(), MatchRange{s.from(), s.to()});
    if (it == matches_.end()) {
        step(1);
        return;
    }
    const std::string text = editor_->buffer().text();
    const std::string with = matcher_->expand(text, *it, replacement_);
    const std::size_t from = it->first;
    editor_->run([&](EditModel& m) { m.apply({{it->first, it->second, with}}, {Selection::at(from + with.size())}); });
    search(false);
    step(1);
}

void FindBar::replaceAll()
{
    if (!editor_ || !matcher_ || editor_->readOnly())
        return;
    const std::string text = editor_->buffer().text();
    const auto all = matcher_->findAll(text);
    if (all.empty())
        return;
    std::vector<TextEdit> edits;
    edits.reserve(all.size());
    for (const MatchRange& m : all)
        edits.push_back({m.first, m.second, matcher_->expand(text, m, replacement_)});
    editor_->run([&](EditModel& m) { m.apply(std::move(edits)); });
    if (onMessage)
        onMessage(all.size() == 1 ? "Replaced 1 match" : "Replaced " + std::to_string(all.size()) + " matches");
    search(false);
}

std::string FindBar::summary() const
{
    if (!error_.empty() && !query_.pattern.empty())
        return error_;
    if (query_.pattern.empty())
        return "";
    if (matches_.empty())
        return "No results";
    const std::string total = matches_.size() >= maxMatches ? std::to_string(maxMatches) + "+" : std::to_string(matches_.size());
    if (current_ < matches_.size())
        return std::to_string(current_ + 1) + "/" + total;
    return total + " results";
}

void FindBar::showCount()
{
    if (!count_)
        return;
    count_->SetInnerRML(escapeRml(summary()));
    count_->SetClass("cm-find-none", !query_.pattern.empty() && matches_.empty());
}

} // namespace cm
