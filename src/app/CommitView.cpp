#include "CommitView.hpp"

#include "FileIcons.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;

namespace {

const char* groupId(CommitView::Group group)
{
    switch (group) {
    case CommitView::Group::Staged: return "staged";
    case CommitView::Group::Changes: return "changes";
    case CommitView::Group::Unversioned: return "unversioned";
    }
    return "";
}

const char* groupTitle(CommitView::Group group)
{
    switch (group) {
    case CommitView::Group::Staged: return "Staged";
    case CommitView::Group::Changes: return "Changes";
    case CommitView::Group::Unversioned: return "Unversioned Files";
    }
    return "";
}

std::string toneOf(char letter)
{
    switch (letter) {
    case 'A': return "cm-vcs-added";
    case 'D': return "cm-vcs-deleted";
    case 'R':
    case 'C': return "cm-vcs-renamed";
    case 'U': return "cm-vcs-conflicted";
    case '?': return "cm-vcs-untracked";
    default: return "cm-vcs-modified";
    }
}

std::string trimmed(const std::string& text)
{
    const std::size_t a = text.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    return text.substr(a, text.find_last_not_of(" \t\r\n") - a + 1);
}

} // namespace

CommitView::CommitView(Rml::Element* content)
{
    Rml::ElementDocument* document = content->GetOwnerDocument();
    content->SetClass("cm-commit", true);
    list_ = content->AppendChild(document->CreateElement("div"));
    list_->SetClassNames("cm-commit-list tm-scroll");
    list_->SetAttribute("tabindex", "0");
    Rml::Element* box = content->AppendChild(document->CreateElement("div"));
    box->SetClass("cm-commit-box", true);
    messageField_ = tmui::TextField(box, {.placeholder = "Commit message", .lines = 4});
    Rml::Element* row = box->AppendChild(document->CreateElement("div"));
    row->SetClass("cm-commit-actions", true);
    amendBox_ = tmui::Checkbox(row, "Amend");
    Rml::Element* spacer = row->AppendChild(document->CreateElement("div"));
    spacer->SetClass("cm-spacer", true);
    commitButton_ = tmui::Button(row, "Commit", {.size = tmui::Size::Small, .icon = "codeman://icons/git-commit.svg", .disabled = true});

    messageField_.onChange([this](const std::string&) { updateButton(); });
    amendBox_.onChange([this](bool on) {
        if (onAmend)
            onAmend(on);
        updateButton();
    });
    commitButton_.onClick([this] {
        if (canCommit() && onCommit)
            onCommit(message(), amend());
    });
    // Ctrl+Enter (Cmd+Enter on macOS) commits from the message box
    listen(box, Rml::EventId::Keydown, [this](Rml::Event& event) {
        const int key = event.GetParameter<int>("key_identifier", 0);
        const bool mod = event.GetParameter<int>("ctrl_key", 0) || event.GetParameter<int>("meta_key", 0);
        if (key == Rml::Input::KI_RETURN && mod) {
            event.StopPropagation();
            if (canCommit() && onCommit)
                onCommit(message(), amend());
        }
    }, true);

    listen(list_, Rml::EventId::Click, [this](Rml::Event& event) {
        Rml::Element* target = event.GetTargetElement();
        for (Rml::Element* e = target; e && e != list_; e = e->GetParentNode()) {
            if (const Rml::Variant* action = e->GetAttribute("data-action")) {
                const std::string what = action->Get<Rml::String>();
                const std::string group = e->GetAttribute("data-group") ? e->GetAttribute("data-group")->Get<Rml::String>() : "";
                std::vector<fs::path> paths;
                if (const Rml::Variant* index = e->GetAttribute("data-index"))
                    paths.push_back(entries_[std::size_t(index->Get<int>())].path);
                else
                    for (const Entry& entry : entries_)
                        if (groupId(entry.group) == group)
                            paths.push_back(entry.path);
                if (what == "stage" && onStage)
                    onStage(paths);
                else if (what == "unstage" && onUnstage)
                    onUnstage(paths);
                return;
            }
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                select(index->Get<int>());
                list_->Focus();
                return;
            }
        }
    });
    listenDoubleClick(list_, [this](Rml::Event& event) {
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                const Entry& entry = entries_[std::size_t(index->Get<int>())];
                event.StopPropagation();
                if (onDiff)
                    onDiff(entry.path, entry.group);
                return;
            }
    });
    listen(list_, Rml::EventId::Keydown, [this](Rml::Event& event) { onListKey(event); });
    render();
}

void CommitView::show(const GitStatus& status, const fs::path& root, const std::string& note)
{
    const fs::path selected = selected_ >= 0 && std::size_t(selected_) < entries_.size() ? entries_[std::size_t(selected_)].path : fs::path();
    const Group selectedGroup = selected_ >= 0 && std::size_t(selected_) < entries_.size() ? entries_[std::size_t(selected_)].group : Group::Changes;
    root_ = root;
    note_ = note;
    entries_.clear();
    for (const auto& [path, file] : status.files) {
        if (file.change == GitChange::Ignored)
            continue;
        if (file.change == GitChange::Untracked) {
            entries_.push_back({path, Group::Unversioned, toneOf('?'), '?'});
            continue;
        }
        if (file.change == GitChange::Conflicted) {
            entries_.push_back({path, Group::Changes, toneOf('U'), 'U'});
            continue;
        }
        if (file.staged != '.')
            entries_.push_back({path, Group::Staged, toneOf(file.staged), file.staged});
        if (file.unstaged != '.')
            entries_.push_back({path, Group::Changes, toneOf(file.unstaged), file.unstaged});
    }
    std::stable_sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
        return a.group != b.group ? a.group < b.group : a.path < b.path;
    });
    selected_ = -1;
    for (std::size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].path == selected && entries_[i].group == selectedGroup)
            selected_ = int(i);
    render();
    updateButton();
}

void CommitView::render()
{
    std::string rml;
    if (!note_.empty()) {
        rml = "<div class=\"cm-commit-note tm-body tm-muted\">" + escapeRml(note_) + "</div>";
        list_->SetInnerRML(rml);
        return;
    }
    if (entries_.empty()) {
        list_->SetInnerRML("<div class=\"cm-commit-note tm-body tm-muted\">No changes. Edits to the project's files show here.</div>");
        return;
    }
    for (Group group : {Group::Staged, Group::Changes, Group::Unversioned}) {
        const std::size_t n = count(group);
        if (n == 0)
            continue;
        const bool staged = group == Group::Staged;
        rml += std::string("<div class=\"cm-commit-group\"><span class=\"tm-label\">") + groupTitle(group) +
               "</span><span class=\"tm-caption tm-faint\">" + std::to_string(n) +
               "</span><span class=\"cm-spacer\"/><span class=\"cm-commit-group-action tm-caption\" data-action=\"" +
               (staged ? "unstage" : "stage") + "\" data-group=\"" + groupId(group) + "\">" +
               (staged ? "Unstage All" : "Stage All") + "</span></div>";
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            const Entry& entry = entries_[i];
            if (entry.group != group)
                continue;
            const fs::path relative = entry.path.lexically_relative(root_);
            const std::string folder = relative.parent_path().generic_string();
            const FileIcon icon = fileIcon(entry.path, false);
            rml += "<div class=\"cm-commit-row" + std::string(int(i) == selected_ ? " cm-selected" : "") + "\" data-row=\"" +
                   std::to_string(i) + "\"><svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src +
                   "\"/><span class=\"tm-body cm-commit-name " + entry.tone + "\">" +
                   escapeRml(relative.filename().string()) + "</span><span class=\"tm-caption tm-faint cm-commit-folder\">" +
                   escapeRml(folder) + "</span><span class=\"cm-spacer\"/><span class=\"tm-caption cm-commit-letter " +
                   entry.tone + "\">" + std::string(1, entry.letter) + "</span><svg class=\"cm-commit-action\" data-action=\"" +
                   (staged ? "unstage" : "stage") + "\" data-index=\"" + std::to_string(i) + "\" src=\"tm://icons/" +
                   (staged ? "minus" : "plus") + ".svg\" title=\"" + (staged ? "Unstage" : "Stage") + "\"/></div>";
        }
    }
    list_->SetInnerRML(rml);
}

std::size_t CommitView::count(Group group) const
{
    return std::size_t(std::count_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.group == group; }));
}

std::vector<fs::path> CommitView::paths(Group group) const
{
    std::vector<fs::path> out;
    for (const Entry& e : entries_)
        if (e.group == group)
            out.push_back(e.path);
    return out;
}

std::string CommitView::message() const { return messageField_.value(); }

void CommitView::setMessage(const std::string& message)
{
    messageField_.setValue(message);
    updateButton();
}

bool CommitView::amend() const { return amendBox_.checked(); }

void CommitView::setAmend(bool amend)
{
    amendBox_.setChecked(amend);
    updateButton();
}

void CommitView::setBusy(bool busy)
{
    busy_ = busy;
    updateButton();
}

bool CommitView::canCommit() const
{
    return !busy_ && note_.empty() && !trimmed(message()).empty() && (amend() || count(Group::Staged) > 0);
}

void CommitView::updateButton() { commitButton_.setDisabled(!canCommit()); }

void CommitView::focus() { messageField_.focus(); }

void CommitView::select(int index)
{
    if (entries_.empty())
        return;
    selected_ = std::clamp(index, 0, int(entries_.size()) - 1);
    render();
}

void CommitView::toggle(int index)
{
    if (index < 0 || std::size_t(index) >= entries_.size())
        return;
    const Entry& entry = entries_[std::size_t(index)];
    if (entry.group == Group::Staged) {
        if (onUnstage)
            onUnstage({entry.path});
    } else if (onStage) {
        onStage({entry.path});
    }
}

void CommitView::onListKey(Rml::Event& event)
{
    using namespace Rml::Input;
    switch (event.GetParameter<int>("key_identifier", 0)) {
    case KI_UP: select(selected_ - 1); break;
    case KI_DOWN: select(selected_ + 1); break;
    case KI_SPACE: toggle(selected_); break;
    case KI_RETURN:
        if (selected_ >= 0 && onDiff)
            onDiff(entries_[std::size_t(selected_)].path, entries_[std::size_t(selected_)].group);
        break;
    default: return;
    }
    event.StopPropagation();
}

} // namespace cm
