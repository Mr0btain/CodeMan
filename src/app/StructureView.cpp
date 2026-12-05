#include "StructureView.hpp"

#include "EditorArea.hpp"
#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>

#include <string>

namespace cm {

namespace {

/** A letter and a tone per kind, like IntelliJ's structure icons */
struct KindStyle {
    const char* letter;
    const char* tone;
};

KindStyle styleOf(const std::string& kind)
{
    if (kind == "namespace")
        return {"N", "cm-kind-neutral"};
    if (kind == "class" || kind == "struct" || kind == "union" || kind == "concept" || kind == "type")
        return {kind == "struct" ? "S" : kind == "type" ? "T" : "C", "cm-kind-accent"};
    if (kind == "enum")
        return {"E", "cm-kind-success"};
    if (kind == "function" || kind == "method")
        return {"f", "cm-kind-warning"};
    if (kind == "field" || kind == "variable")
        return {"v", "cm-kind-success"};
    if (kind == "macro")
        return {"#", "cm-kind-danger"};
    if (kind == "target")
        return {"T", "cm-kind-danger"};
    return {"•", "cm-kind-neutral"};
}

} // namespace

StructureView::StructureView(Rml::Element* list) : list_(list)
{
    render("No file open");
    const std::weak_ptr<char> alive = alive_;
    listen(list_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-item")) {
                const int i = index->Get<int>();
                if (i >= 0 && std::size_t(i) < items_.size() && onJump)
                    onJump(items_[std::size_t(i)].nameStart);
                return;
            }
    });
}

void StructureView::show(const EditorTab* tab, bool refresh)
{
    const Syntax* syntax = tab && tab->editor ? tab->editor->syntax() : nullptr;
    if (!refresh && tab == tab_ && syntax == syntax_)
        return;
    const bool same = tab == tab_ && syntax == syntax_;
    tab_ = tab;
    syntax_ = syntax;
    if (!tab) {
        items_.clear();
        render("No file open");
    } else if (!syntax || !syntax->hasOutline()) {
        items_.clear();
        render("No structure for " + (tab->language.empty() ? std::string("this file") : tab->language) + " files");
    } else if (refresh && same && syntax->outlineFound()) {
        // After a parse: the outline found with it, on the parse thread
        items_ = syntax->lastOutline();
        render("Nothing to show");
    } else if (refresh && same && fromTree_) {
        return; // a parse that started before the outline was wanted: nothing new
    } else {
        // A new file, or the first tree for it
        fromTree_ = syntax->hasTree();
        items_ = syntax->outline(tab->editor->buffer());
        render(fromTree_ ? "Nothing to show" : "Reading the file...");
    }
    if (tab && tab->editor)
        select(tab->editor->caret());
}

void StructureView::render(const std::string& empty)
{
    selected_ = -1;
    std::string rml;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const OutlineItem& item = items_[i];
        const KindStyle style = styleOf(item.kind);
        rml += "<div class=\"cm-structure-item\" data-item=\"" + std::to_string(i) + "\" style=\"padding-left: " +
               std::to_string(8 + 16 * item.depth) + "dp\">";
        rml += "<span class=\"cm-kind " + std::string(style.tone) + " tm-caption\">" + style.letter + "</span>";
        rml += "<span class=\"tm-body\">" + escapeRml(item.name) + "</span>";
        if (!item.context.empty() && item.context != item.name)
            rml += "<span class=\"tm-caption tm-faint\">" + escapeRml(item.context) + "</span>";
        rml += "</div>";
    }
    if (items_.empty())
        rml = "<div class=\"cm-open-files-empty tm-body tm-muted\">" + escapeRml(empty) + "</div>";
    list_->SetInnerRML(rml);
    rows_.clear();
    for (int i = 0; i < list_->GetNumChildren(); ++i)
        rows_.push_back(list_->GetChild(i));
}

void StructureView::select(std::size_t offset)
{
    int best = -1;
    for (std::size_t i = 0; i < items_.size(); ++i)
        if (items_[i].start <= offset && offset <= items_[i].end)
            best = int(i); // later items holding it are deeper
    if (best == selected_ || rows_.size() != items_.size())
        return;
    if (selected_ >= 0)
        rows_[std::size_t(selected_)]->SetClass("cm-selected", false);
    selected_ = best;
    if (selected_ >= 0) {
        rows_[std::size_t(selected_)]->SetClass("cm-selected", true);
        rows_[std::size_t(selected_)]->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
    }
}

} // namespace cm
