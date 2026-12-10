#include "GitLogView.hpp"

#include "FileIcons.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cctype>
#include <ctime>

namespace cm {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s)
{
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool contains(const std::string& text, const std::string& lowered)
{
    return lower(text).find(lowered) != std::string::npos;
}

std::tm localTime(std::int64_t time)
{
    const std::time_t t = std::time_t(time);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

std::string toneOf(char letter)
{
    switch (letter) {
    case 'A': return "cm-vcs-added";
    case 'D': return "cm-vcs-deleted";
    case 'R':
    case 'C': return "cm-vcs-renamed";
    default: return "cm-vcs-modified";
    }
}

/** A ref's chip: HEAD's branch strong, tags and remote branches plain */
std::string refChip(const std::string& ref)
{
    std::string text = ref, tone = "cm-ref-branch";
    if (ref.rfind("HEAD -> ", 0) == 0) {
        text = ref.substr(8);
        tone = "cm-ref-head";
    } else if (ref == "HEAD") {
        tone = "cm-ref-head";
    } else if (ref.rfind("tag: ", 0) == 0) {
        text = ref.substr(5);
        tone = "cm-ref-tag";
    } else if (ref.find('/') != std::string::npos) {
        tone = "cm-ref-remote";
    }
    return "<span class=\"cm-ref tm-caption " + tone + "\">" + escapeRml(text) + "</span>";
}

} // namespace

std::string commitDate(std::int64_t time, std::int64_t now)
{
    if (now == 0)
        now = std::int64_t(std::time(nullptr));
    static const char* const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::tm when = localTime(time);
    const std::tm today = localTime(now);
    const std::tm yesterday = localTime(now - 86400);
    char clock[16];
    std::snprintf(clock, sizeof(clock), "%02d:%02d", when.tm_hour, when.tm_min);
    auto sameDay = [&](const std::tm& a) { return a.tm_year == when.tm_year && a.tm_yday == when.tm_yday; };
    if (sameDay(today))
        return std::string("Today ") + clock;
    if (sameDay(yesterday))
        return std::string("Yesterday ") + clock;
    std::string date = std::string(months[std::clamp(when.tm_mon, 0, 11)]) + " " + std::to_string(when.tm_mday);
    if (when.tm_year != today.tm_year)
        date += ", " + std::to_string(when.tm_year + 1900);
    return date;
}

GitLogView::GitLogView(Rml::Element* content)
{
    Rml::ElementDocument* document = content->GetOwnerDocument();
    content->SetClass("cm-gitlog", true);
    Rml::Element* left = content->AppendChild(document->CreateElement("div"));
    left->SetClass("cm-gitlog-left", true);
    Rml::Element* bar = left->AppendChild(document->CreateElement("div"));
    bar->SetClass("cm-gitlog-bar", true);
    filterField_ = tmui::TextField(bar, {.placeholder = "Filter: text, author, hash or branch", .size = tmui::Size::Small});
    filterField_.onChange([this](const std::string& text) { setFilter(text); });
    list_ = left->AppendChild(document->CreateElement("div"));
    list_->SetClassNames("cm-gitlog-list tm-scroll");
    list_->SetAttribute("tabindex", "0");
    Rml::Element* splitter = content->AppendChild(document->CreateElement("div"));
    splitter->SetClass("cm-gitlog-rule", true);
    details_ = content->AppendChild(document->CreateElement("div"));
    details_->SetClassNames("cm-gitlog-details tm-scroll");
    details_->SetAttribute("tabindex", "0");

    listen(list_, Rml::EventId::Click, [this](Rml::Event& event) {
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode()) {
            if (e->GetAttribute("data-more")) {
                if (onMore)
                    onMore();
                return;
            }
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                select(index->Get<int>());
                list_->Focus();
                return;
            }
        }
    });
    listen(list_, Rml::EventId::Keydown, [this](Rml::Event& event) { onKey(event); });
    auto fileAt = [this](Rml::Event& event) -> int {
        for (Rml::Element* e = event.GetTargetElement(); e && e != details_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-file"))
                return index->Get<int>();
        return -1;
    };
    listen(details_, Rml::EventId::Click, [this, fileAt](Rml::Event& event) {
        const int index = fileAt(event);
        if (index < 0)
            return;
        selectedFile_ = index;
        details_->Focus();
        renderDetails();
    });
    listenDoubleClick(details_, [this, fileAt](Rml::Event& event) {
        const int index = fileAt(event);
        const GitCommit* commit = selected();
        if (index >= 0 && commit && onFileDiff) {
            event.StopPropagation();
            onFileDiff(*commit, files_[std::size_t(index)]);
        }
    });
    listen(details_, Rml::EventId::Keydown, [this](Rml::Event& event) {
        using namespace Rml::Input;
        const int key = event.GetParameter<int>("key_identifier", 0);
        if (files_.empty())
            return;
        if (key == KI_UP || key == KI_DOWN) {
            selectedFile_ = std::clamp(selectedFile_ + (key == KI_UP ? -1 : 1), 0, int(files_.size()) - 1);
            renderDetails();
        } else if (key == KI_RETURN && selectedFile_ >= 0) {
            if (const GitCommit* commit = selected(); commit && onFileDiff)
                onFileDiff(*commit, files_[std::size_t(selectedFile_)]);
        } else {
            return;
        }
        event.StopPropagation();
    });
    render();
    renderDetails();
}

void GitLogView::setCommits(std::vector<GitCommit> commits, bool more)
{
    commits_ = std::move(commits);
    more_ = more;
    note_.clear();
    render();
    // The selection, if it's still there; else the first commit
    if (selectedHash_.empty() || !selectHash(selectedHash_)) {
        selectedHash_.clear();
        if (!shown_.empty())
            select(0);
        else
            renderDetails();
    }
}

void GitLogView::appendCommits(std::vector<GitCommit> commits, bool more)
{
    for (GitCommit& c : commits)
        commits_.push_back(std::move(c));
    more_ = more;
    render();
}

void GitLogView::setNote(const std::string& note)
{
    note_ = note;
    commits_.clear();
    selectedHash_.clear();
    detailsHash_.clear();
    files_.clear();
    message_.clear();
    render();
    renderDetails();
}

void GitLogView::setFilter(const std::string& filter)
{
    filter_ = filter;
    if (filterField_.value() != filter)
        filterField_.setValue(filter);
    render();
}

bool GitLogView::matches(const GitCommit& commit) const
{
    std::string f = filter_;
    f.erase(0, f.find_first_not_of(' '));
    while (!f.empty() && f.back() == ' ')
        f.pop_back();
    if (f.empty())
        return true;
    const std::string q = lower(f);
    if (commit.hash.rfind(q, 0) == 0 || contains(commit.subject, q) || contains(commit.author, q))
        return true;
    return std::any_of(commit.refs.begin(), commit.refs.end(), [&](const std::string& r) { return contains(r, q); });
}

void GitLogView::render()
{
    shown_.clear();
    if (!note_.empty()) {
        list_->SetInnerRML("<div class=\"cm-commit-note tm-body tm-muted\">" + escapeRml(note_) + "</div>");
        return;
    }
    std::string rml;
    for (std::size_t i = 0; i < commits_.size(); ++i) {
        const GitCommit& c = commits_[i];
        if (!matches(c))
            continue;
        const int row = int(shown_.size());
        shown_.push_back(i);
        rml += "<div class=\"cm-gitlog-row" + std::string(c.hash == selectedHash_ ? " cm-selected" : "") +
               "\" data-row=\"" + std::to_string(row) + "\"><span class=\"cm-gitlog-subject\">";
        for (const std::string& ref : c.refs)
            rml += refChip(ref);
        rml += "<span class=\"tm-body\">" + escapeRml(c.subject) + "</span></span><span class=\"tm-caption tm-muted cm-gitlog-author\">" +
               escapeRml(c.author) + "</span><span class=\"tm-caption tm-faint cm-gitlog-date\">" + escapeRml(commitDate(c.time)) +
               "</span></div>";
    }
    if (commits_.empty())
        rml = "<div class=\"cm-commit-note tm-body tm-muted\">No commits yet.</div>";
    else if (shown_.empty())
        rml += "<div class=\"cm-commit-note tm-body tm-muted\">No commits match. Older ones may not be loaded yet.</div>";
    if (more_)
        rml += "<div class=\"cm-gitlog-more tm-caption\" data-more=\"1\">Load more</div>";
    list_->SetInnerRML(rml);
}

void GitLogView::renderDetails()
{
    const GitCommit* c = selected();
    if (!c) {
        details_->SetInnerRML("");
        return;
    }
    std::string rml = "<div class=\"cm-gitlog-message tm-body\">";
    const std::string message = detailsHash_ == c->hash && !message_.empty() ? message_ : c->subject;
    // The subject strong, then the body as lines
    std::size_t pos = 0;
    bool first = true;
    while (pos <= message.size()) {
        std::size_t end = message.find('\n', pos);
        if (end == std::string::npos)
            end = message.size();
        const std::string line = message.substr(pos, end - pos);
        rml += first ? "<div class=\"tm-label\">" + escapeRml(line) + "</div>"
                     : "<div class=\"cm-gitlog-body\">" + (line.empty() ? std::string("&nbsp;") : escapeRml(line)) + "</div>";
        first = false;
        pos = end + 1;
    }
    // Text in spans: a flex row shows only elements
    rml += "</div><div class=\"cm-gitlog-meta tm-caption tm-muted\"><span>" + escapeRml(c->author) + " &lt;" +
           escapeRml(c->email) + "&gt;</span></div><div class=\"cm-gitlog-meta tm-caption tm-muted\"><span>" +
           escapeRml(commitDate(c->time)) + " ·</span><span class=\"cm-gitlog-hash\">" + escapeRml(c->hash.substr(0, 10)) +
           "</span></div>";
    if (!c->refs.empty()) {
        rml += "<div class=\"cm-gitlog-meta\">";
        for (const std::string& ref : c->refs)
            rml += refChip(ref);
        rml += "</div>";
    }
    if (detailsHash_ == c->hash) {
        rml += "<div class=\"cm-commit-group\"><span class=\"tm-label\">Changed files</span><span class=\"tm-caption tm-faint\">" +
               std::to_string(files_.size()) + "</span></div>";
        for (std::size_t i = 0; i < files_.size(); ++i) {
            const GitCommitFile& f = files_[i];
            const fs::path relative = f.path.lexically_relative(root_);
            const FileIcon icon = fileIcon(f.path, false);
            const std::string tone = toneOf(f.letter);
            std::string folder = relative.parent_path().generic_string();
            if (!f.from.empty())
                folder = "from " + f.from.lexically_relative(root_).generic_string();
            rml += "<div class=\"cm-commit-row" + std::string(int(i) == selectedFile_ ? " cm-selected" : "") +
                   "\" data-file=\"" + std::to_string(i) + "\"><svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src +
                   "\"/><span class=\"tm-body cm-commit-name " + tone + "\">" + escapeRml(relative.filename().string()) +
                   "</span><span class=\"tm-caption tm-faint cm-commit-folder\">" + escapeRml(folder) +
                   "</span><span class=\"cm-spacer\"/><span class=\"tm-caption cm-commit-letter " + tone + "\">" +
                   std::string(1, f.letter) + "</span></div>";
        }
    }
    details_->SetInnerRML(rml);
}

void GitLogView::setDetails(const std::string& hash, const std::string& message, std::vector<GitCommitFile> files,
                            const fs::path& root)
{
    if (hash != selectedHash_)
        return;
    detailsHash_ = hash;
    message_ = message;
    while (!message_.empty() && (message_.back() == '\n' || message_.back() == '\r'))
        message_.pop_back();
    files_ = std::move(files);
    root_ = root;
    selectedFile_ = files_.empty() ? -1 : 0;
    renderDetails();
}

void GitLogView::select(int shownIndex)
{
    if (shown_.empty())
        return;
    shownIndex = std::clamp(shownIndex, 0, int(shown_.size()) - 1);
    const GitCommit& commit = commits_[shown_[std::size_t(shownIndex)]];
    const bool changed = commit.hash != selectedHash_;
    selectedHash_ = commit.hash;
    // The class moves without building the list again
    for (int i = 0; i < list_->GetNumChildren(); ++i) {
        Rml::Element* row = list_->GetChild(i);
        if (const Rml::Variant* index = row->GetAttribute("data-row")) {
            const bool on = index->Get<int>() == shownIndex;
            if (row->IsClassSet("cm-selected") != on)
                row->SetClass("cm-selected", on);
            if (on)
                row->ScrollIntoView(false);
        }
    }
    if (changed) {
        files_.clear();
        selectedFile_ = -1;
        renderDetails();
        if (onSelect)
            onSelect(commit);
    }
}

bool GitLogView::selectHash(const std::string& hash)
{
    if (hash.empty())
        return false;
    for (std::size_t row = 0; row < shown_.size(); ++row)
        if (commits_[shown_[row]].hash.rfind(hash, 0) == 0) {
            select(int(row));
            return true;
        }
    return false;
}

const GitCommit* GitLogView::selected() const
{
    for (const GitCommit& c : commits_)
        if (c.hash == selectedHash_)
            return &c;
    return nullptr;
}

void GitLogView::focus() { list_->Focus(); }

void GitLogView::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    int row = -1;
    for (std::size_t i = 0; i < shown_.size(); ++i)
        if (commits_[shown_[i]].hash == selectedHash_)
            row = int(i);
    switch (event.GetParameter<int>("key_identifier", 0)) {
    case KI_UP: select(row - 1); break;
    case KI_DOWN: select(row + 1); break;
    case KI_HOME: select(0); break;
    case KI_END: select(int(shown_.size()) - 1); break;
    case KI_RETURN: details_->Focus(); break;
    default: return;
    }
    event.StopPropagation();
}

} // namespace cm
