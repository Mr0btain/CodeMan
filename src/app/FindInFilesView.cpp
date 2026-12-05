#include "FindInFilesView.hpp"

#include "FileIcons.hpp"

#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/components/Button.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;
using namespace Rml::Input;

namespace {

constexpr float rowHeight = 26.f;
constexpr std::size_t none = std::size_t(-1);

Rml::Element* addDiv(Rml::Element* parent, const char* classes)
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    return parent->AppendChild(std::move(element));
}

/** A line with its match marked, leading blanks trimmed */
std::string markedLine(const LineMatch& m)
{
    std::size_t start = 0;
    while (start < m.column && (m.lineText[start] == ' ' || m.lineText[start] == '\t'))
        ++start;
    const std::size_t end = std::min(m.lineText.size(), m.column + m.length);
    return escapeRml(m.lineText.substr(start, m.column - start)) + "<span class=\"cm-match\">" +
           escapeRml(m.lineText.substr(m.column, end - m.column)) + "</span>" + escapeRml(m.lineText.substr(end));
}

int rowAtEvent(const tmui::LazyColumn& list, Rml::Event& event)
{
    Rml::Element* element = list.element();
    const float y = event.GetParameter<float>("mouse_y", 0.f) - element->GetAbsoluteOffset(Rml::BoxArea::Content).y +
                    element->GetScrollTop();
    const auto row = list.rowAt(y);
    return row ? int(*row) : -1;
}

} // namespace

FindInFilesView::FindInFilesView(tmui::App& app, Timers& timers, Rml::Element* toolWindow)
    : app_(app), timers_(timers), toolHost_(toolWindow)
{
    toolTitle_ = addDiv(toolHost_, "cm-tool-subtitle tm-caption tm-muted");
    toolList_ = tmui::LazyColumn(addDiv(toolHost_, "cm-tool-list-host"), {});
    toolList_.element()->SetClass("cm-tool-list", true);
    toolList_.setRows(0, rowHeight, [](Rml::Element*, std::size_t) {});
    listen(toolList_.element(), Rml::EventId::Click, [this](Rml::Event& event) {
        const int row = rowAtEvent(toolList_, event);
        if (row >= 0) {
            toolSelected_ = std::size_t(row);
            toolList_.refresh();
            if (toolRows_[toolSelected_].match != none)
                openToolRow(toolSelected_);
        }
    });
    listen(toolList_.element(), Rml::EventId::Keydown, [this](Rml::Event& event) {
        const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
        if (toolRows_.empty())
            return;
        if (key == KI_UP || key == KI_DOWN) {
            const int by = key == KI_UP ? -1 : 1;
            toolSelected_ = std::size_t(std::clamp(int(toolSelected_) + by, 0, int(toolRows_.size()) - 1));
            toolList_.refresh();
            toolList_.scrollToIndex(toolSelected_);
            event.StopPropagation();
        } else if (key == KI_RETURN || key == KI_NUMPADENTER) {
            openToolRow(toolSelected_);
            event.StopPropagation();
        }
    });
}

FindInFilesView::~FindInFilesView()
{
    alive_.reset();
    engine_.cancel();
}

std::string FindInFilesView::relative(const fs::path& path) const
{
    const fs::path rel = path.lexically_relative(root_);
    return rel.empty() || *rel.begin() == ".." ? path.generic_string() : rel.generic_string();
}

void FindInFilesView::open(const fs::path& root, std::string query, bool replace)
{
    overlay_.close();
    root_ = root;
    if (!query.empty())
        query_.pattern = std::move(query);
    build(replace);
    search();
}

void FindInFilesView::close() { overlay_.close(); }

void FindInFilesView::build(bool replace)
{
    const std::string rml = "<div class=\"tm-overlay-panel tm-glass cm-quick cm-find-files\"><div class=\"tm-noise\"/>"
                            "<div class=\"cm-quick-title tm-label tm-muted\">" +
                            std::string(replace ? "Replace in Files" : "Find in Files") +
                            "</div><div id=\"fif-query\" class=\"cm-find-row\"/><div id=\"fif-replace\" class=\"cm-find-row\"/>"
                            "<div id=\"fif-status\" class=\"tm-caption tm-muted\"/><div id=\"fif-results\" class=\"cm-fif-results\"/>"
                            "<div id=\"fif-footer\" class=\"cm-find-row\"/></div>";
    overlay_ = tmui::Overlay::open(app_.context(), rml, {.bodyClass = "cm-quick-layer", .closeOnResize = true});
    if (!overlay_.isOpen())
        return;
    Rml::ElementDocument* document = overlay_.document();

    Rml::Element* queryRow = document->GetElementById("fif-query");
    tmui::SearchField field(queryRow, {.placeholder = "Text to find", .query = query_.pattern, .size = tmui::Size::Small});
    field.element()->SetClass("cm-find-field", true);
    field.onChange([this](const std::string& text) {
        query_.pattern = text;
        schedule();
    });
    auto chip = [&](const char* label, bool on, bool SearchQuery::*member) {
        tmui::FilterChip(queryRow, label, on).onChange([this, member](bool checked) {
            query_.*member = checked;
            schedule();
        });
    };
    chip("Aa", query_.matchCase, &SearchQuery::matchCase);
    chip("W", query_.wholeWords, &SearchQuery::wholeWords);
    chip(".*", query_.regex, &SearchQuery::regex);
    tmui::TextField maskField(queryRow, {.placeholder = "File mask: *.cpp, *.h", .value = mask_, .size = tmui::Size::Small});
    maskField.element()->SetClass("cm-mask-field", true);
    maskField.onChange([this](const std::string& text) {
        mask_ = text;
        schedule();
    });

    Rml::Element* replaceRow = document->GetElementById("fif-replace");
    if (replace) {
        replaceField_ = tmui::TextField(replaceRow, {.placeholder = "Replace with", .value = replacement_, .size = tmui::Size::Small});
        replaceField_.element()->SetClass("cm-find-field", true);
        replaceField_.onChange([this](const std::string& text) { replacement_ = text; });
        tmui::Button(replaceRow, "Replace All", {.variant = tmui::Variant::Primary, .size = tmui::Size::Small}).onClick([this] {
            if (!matcher_ || results_.empty() || searching_ || !onReplaceAll)
                return;
            const std::size_t replaced = onReplaceAll(results_, *matcher_, replacement_);
            if (onMessage)
                onMessage("Replaced " + std::to_string(replaced) + (replaced == 1 ? " match" : " matches"));
            search();
        });
    } else {
        replaceRow->SetClass("cm-hidden", true);
    }
    status_ = document->GetElementById("fif-status");

    list_ = tmui::LazyColumn(document->GetElementById("fif-results"), {});
    list_.element()->SetClass("cm-fif-list", true);
    list_.setRows(0, rowHeight, [this](Rml::Element* row, std::size_t i) { renderPopupRow(row, i); });
    listen(list_.element(), Rml::EventId::Click, [this](Rml::Event& event) {
        const int row = rowAtEvent(list_, event);
        if (row >= 0)
            choose(std::size_t(row));
    });

    Rml::Element* footer = document->GetElementById("fif-footer");
    addDiv(footer, "cm-spacer");
    tmui::Button(footer, "Open in Find Window", {.variant = tmui::Variant::Secondary, .size = tmui::Size::Small})
        .onClick([this] { openInToolWindow(); });

    // Up and Down go through the results while typing goes on in the field
    listen(document, Rml::EventId::Keydown, [this](Rml::Event& event) {
        const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
        const bool ctrl = event.GetParameter<int>("ctrl_key", 0) || event.GetParameter<int>("meta_key", 0);
        int by = 0;
        if (key == KI_UP)
            by = -1;
        else if (key == KI_DOWN)
            by = 1;
        else if (key == KI_PRIOR)
            by = -10;
        else if (key == KI_NEXT)
            by = 10;
        else if (key == KI_RETURN || key == KI_NUMPADENTER) {
            Rml::Element* target = event.GetTargetElement();
            bool inReplace = false;
            for (Rml::Element* e = target; e; e = e->GetParentNode())
                inReplace = inReplace || e->GetId() == "fif-replace";
            if (ctrl)
                openInToolWindow();
            else if (!inReplace)
                choose(selected_);
            event.StopPropagation();
            return;
        }
        if (by != 0) {
            move(by);
            event.StopPropagation();
        }
    }, true);
    field.focus();
    showStatus();
}

void FindInFilesView::setQuery(const SearchQuery& query, const std::string& mask)
{
    query_ = query;
    mask_ = mask;
    search();
}

void FindInFilesView::schedule()
{
    timers_.restart(debounce_, std::chrono::milliseconds(150), [this] { search(); });
}

void FindInFilesView::search()
{
    ++generation_;
    engine_.cancel();
    results_.clear();
    flat_.clear();
    selected_ = 0;
    matchCount_ = 0;
    error_.clear();
    summary_ = {};
    searching_ = false;
    matcher_.reset();
    if (query_.pattern.empty()) {
        if (list_)
            list_.setCount(0);
        showStatus();
        return;
    }
    std::string error;
    std::unique_ptr<Matcher> compiled = Matcher::compile(query_, &error);
    if (!compiled) {
        error_ = error;
        if (list_)
            list_.setCount(0);
        showStatus();
        return;
    }
    matcher_ = std::move(compiled);
    FindInFilesOptions options = baseOptions ? baseOptions() : FindInFilesOptions{};
    options.query = query_;
    options.fileMask = mask_;
    searching_ = true;
    const int generation = generation_;
    auto alive = std::weak_ptr<char>(alive_);
    engine_.start(
        root_, matcher_, std::move(options),
        [this, generation, alive](std::vector<FileMatches> batch) {
            app_.post([this, generation, alive, batch = std::move(batch)]() mutable {
                if (!alive.expired() && generation == generation_)
                    received(std::move(batch));
            });
        },
        [this, generation, alive](FindInFilesSummary summary) {
            app_.post([this, generation, alive, summary] {
                if (!alive.expired() && generation == generation_)
                    finished(summary);
            });
        });
    if (list_)
        list_.setCount(0);
    showStatus();
}

void FindInFilesView::received(std::vector<FileMatches> batch)
{
    for (FileMatches& file : batch) {
        matchCount_ += file.matches.size();
        results_.push_back(std::move(file));
    }
    // Flattened in arrival order while searching; sorted by path when done
    flat_.clear();
    for (std::size_t f = 0; f < results_.size(); ++f)
        for (std::size_t m = 0; m < results_[f].matches.size(); ++m)
            flat_.push_back({f, m});
    if (list_)
        list_.setCount(flat_.size());
    showStatus();
}

void FindInFilesView::finished(FindInFilesSummary summary)
{
    searching_ = false;
    summary_ = summary;
    std::sort(results_.begin(), results_.end(), [](const FileMatches& a, const FileMatches& b) { return a.path < b.path; });
    flat_.clear();
    for (std::size_t f = 0; f < results_.size(); ++f)
        for (std::size_t m = 0; m < results_[f].matches.size(); ++m)
            flat_.push_back({f, m});
    selected_ = 0;
    if (list_) {
        list_.setCount(flat_.size());
        list_.refresh();
    }
    showStatus();
}

void FindInFilesView::showStatus()
{
    if (!status_ || !overlay_.isOpen())
        return;
    std::string text;
    if (!error_.empty())
        text = error_;
    else if (query_.pattern.empty())
        text = "Type to search " + root_.filename().string();
    else if (searching_)
        text = "Searching… " + std::to_string(matchCount_) + " matches so far";
    else if (matchCount_ == 0)
        text = "Nothing found in " + std::to_string(summary_.files) + " files";
    else
        text = std::to_string(matchCount_) + (matchCount_ == 1 ? " match in " : " matches in ") + std::to_string(results_.size()) +
               (results_.size() == 1 ? " file" : " files") + (summary_.truncated ? " (stopped at the limit)" : "");
    status_->SetInnerRML(escapeRml(text));
}

void FindInFilesView::renderPopupRow(Rml::Element* row, std::size_t index)
{
    if (index >= flat_.size())
        return;
    const Row& r = flat_[index];
    const FileMatches& file = results_[r.file];
    const LineMatch& m = file.matches[r.match];
    row->SetClass("cm-selected", index == selected_);
    row->SetInnerRML("<div class=\"cm-fif-row\"><span class=\"tm-body cm-fif-text tm-numeric\">" + markedLine(m) +
                     "</span><span class=\"tm-caption tm-faint cm-fif-where\">" + escapeRml(file.path.filename().string()) +
                     " " + std::to_string(m.line + 1) + "</span></div>");
}

void FindInFilesView::move(int by)
{
    if (flat_.empty())
        return;
    selected_ = std::size_t(std::clamp(int(selected_) + by, 0, int(flat_.size()) - 1));
    list_.refresh();
    list_.scrollToIndex(selected_);
}

void FindInFilesView::choose(std::size_t index)
{
    if (index >= flat_.size())
        return;
    const FileMatches& file = results_[flat_[index].file];
    const LineMatch& m = file.matches[flat_[index].match];
    const fs::path path = file.path;
    const std::size_t offset = m.offset, length = m.length;
    overlay_.close();
    if (onOpenMatch)
        app_.post([this, path, offset, length, alive = std::weak_ptr<char>(alive_)] {
            if (!alive.expired())
                onOpenMatch(path, offset, length);
        });
}

void FindInFilesView::openInToolWindow()
{
    overlay_.close();
    toolResults_ = results_;
    toolRoot_ = root_;
    std::size_t matches = 0;
    for (const FileMatches& f : toolResults_)
        matches += f.matches.size();
    fillToolWindow("\"" + query_.pattern + "\": " + std::to_string(matches) + (matches == 1 ? " match in " : " matches in ") +
                   std::to_string(toolResults_.size()) + (toolResults_.size() == 1 ? " file" : " files"));
}

void FindInFilesView::showResults(const std::string& title, const fs::path& root, std::vector<FileMatches> results)
{
    toolResults_ = std::move(results);
    toolRoot_ = root;
    fillToolWindow(title);
}

void FindInFilesView::fillToolWindow(const std::string& title)
{
    std::sort(toolResults_.begin(), toolResults_.end(), [](const FileMatches& a, const FileMatches& b) { return a.path < b.path; });
    toolRows_.clear();
    for (std::size_t f = 0; f < toolResults_.size(); ++f) {
        toolRows_.push_back({f, none});
        for (std::size_t m = 0; m < toolResults_[f].matches.size(); ++m)
            toolRows_.push_back({f, m});
    }
    toolSelected_ = toolRows_.size() > 1 ? 1 : 0;
    toolTitle_->SetInnerRML(escapeRml(title));
    toolList_.setRows(toolRows_.size(), rowHeight, [this](Rml::Element* row, std::size_t i) { renderToolRow(row, i); });
    if (onShowToolWindow)
        onShowToolWindow(true);
}

void FindInFilesView::focusToolWindow() { toolList_.element()->Focus(true); }

void FindInFilesView::renderToolRow(Rml::Element* row, std::size_t index)
{
    if (index >= toolRows_.size())
        return;
    const Row& r = toolRows_[index];
    const FileMatches& file = toolResults_[r.file];
    row->SetClass("cm-selected", index == toolSelected_);
    if (r.match == none) {
        const fs::path rel = file.path.lexically_relative(toolRoot_);
        const std::string folder = rel.has_parent_path() ? rel.parent_path().generic_string() : "";
        const FileIcon icon = fileIcon(file.path);
        row->SetInnerRML("<div class=\"cm-fif-row cm-fif-file\"><svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src + "\"/>"
                         "<span class=\"tm-label\">" + escapeRml(file.path.filename().string()) +
                         "</span><span class=\"tm-caption tm-faint\">" + escapeRml(folder) + "</span><span class=\"tm-caption tm-muted\">" +
                         std::to_string(file.matches.size()) + "</span></div>");
        return;
    }
    const LineMatch& m = file.matches[r.match];
    row->SetInnerRML("<div class=\"cm-fif-row cm-fif-match\"><span class=\"tm-caption tm-faint cm-fif-line\">" +
                     std::to_string(m.line + 1) + "</span><span class=\"tm-body tm-numeric cm-fif-text\">" + markedLine(m) +
                     "</span></div>");
}

void FindInFilesView::openToolRow(std::size_t index)
{
    if (index >= toolRows_.size())
        return;
    const Row& r = toolRows_[index];
    const FileMatches& file = toolResults_[r.file];
    const LineMatch& m = file.matches[r.match == none ? 0 : r.match];
    if (onOpenMatch)
        onOpenMatch(file.path, m.offset, m.length);
}

} // namespace cm
