#include "ProblemsView.hpp"

#include "FileIcons.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>

#include <algorithm>

namespace cm {

namespace fs = std::filesystem;

namespace {

struct SeverityStyle {
    const char* letter;
    const char* tone;
    const char* name;
};

SeverityStyle styleOf(int severity)
{
    switch (severity) {
    case 1:
        return {"!", "cm-kind-danger", "error"};
    case 2:
        return {"!", "cm-kind-warning", "warning"};
    case 3:
        return {"i", "cm-kind-accent", "information"};
    default:
        return {"?", "cm-kind-neutral", "hint"};
    }
}

} // namespace

ProblemsView::ProblemsView(Rml::Element* list) : list_(list)
{
    show({}, [](const fs::path&) { return std::string(); });
    const std::weak_ptr<char> alive = alive_;
    listen(list_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                const int i = index->Get<int>();
                if (i >= 0 && std::size_t(i) < rows_.size() && onOpen) {
                    const Row row = rows_[std::size_t(i)]; // onOpen may show the list again
                    onOpen(row.file, row.problem);
                }
                return;
            }
    });
}

void ProblemsView::show(const std::map<fs::path, std::vector<Diagnostic>>& problems,
                        const std::function<std::string(const fs::path&)>& relative)
{
    rows_.clear();
    errors_ = warnings_ = 0;
    // Files with errors first, then by name
    std::vector<const std::pair<const fs::path, std::vector<Diagnostic>>*> files;
    for (const auto& entry : problems)
        files.push_back(&entry);
    auto worst = [](const std::vector<Diagnostic>& list) {
        int w = 4;
        for (const Diagnostic& d : list)
            w = std::min(w, d.severity);
        return w;
    };
    std::stable_sort(files.begin(), files.end(), [&](auto* a, auto* b) { return worst(a->second) < worst(b->second); });

    std::string rml;
    for (const auto* entry : files) {
        std::vector<Diagnostic> list = entry->second;
        std::stable_sort(list.begin(), list.end(), [](const Diagnostic& a, const Diagnostic& b) {
            return a.severity != b.severity ? a.severity < b.severity
                                            : (a.start.line != b.start.line ? a.start.line < b.start.line
                                                                            : a.start.character < b.start.character);
        });
        const FileIcon icon = fileIcon(entry->first);
        const std::string where = relative(entry->first.parent_path());
        rml += "<div class=\"cm-problem-file\">";
        rml += "<svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src + "\"/>";
        rml += "<span class=\"tm-body\">" + escapeRml(entry->first.filename().string()) + "</span>";
        if (!where.empty() && where != ".")
            rml += "<span class=\"tm-caption tm-faint\">" + escapeRml(where) + "</span>";
        rml += "<span class=\"tm-caption tm-muted\">" + std::to_string(list.size()) +
               (list.size() == 1 ? " problem" : " problems") + "</span>";
        rml += "</div>";
        for (const Diagnostic& d : list) {
            if (d.severity == 1)
                ++errors_;
            else if (d.severity == 2)
                ++warnings_;
            const SeverityStyle style = styleOf(d.severity);
            // The first line of the message; the rest is clangd's notes
            std::string message = d.message.substr(0, d.message.find('\n'));
            if (!d.source.empty())
                message = d.source + ": " + message;
            rml += "<div class=\"cm-problem\" data-row=\"" + std::to_string(rows_.size()) + "\" title=\"" + style.name + "\">";
            rml += "<span class=\"cm-kind " + std::string(style.tone) + " tm-caption\">" + style.letter + "</span>";
            rml += "<span class=\"tm-body cm-problem-message\">" + escapeRml(message) + "</span>";
            rml += "<span class=\"tm-caption tm-faint\">" + std::to_string(d.start.line + 1) + ":" +
                   std::to_string(d.start.character + 1) + "</span>";
            rml += "</div>";
            rows_.push_back({entry->first, d});
        }
    }
    if (rows_.empty())
        rml = "<div class=\"cm-open-files-empty tm-body tm-muted\">No problems in the open files</div>";
    list_->SetInnerRML(rml);
}

} // namespace cm
