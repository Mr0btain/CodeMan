#include "JavaBuildView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>

namespace cm {

JavaBuildView::JavaBuildView(Rml::Element* content)
{
    Rml::ElementDocument* document = content->GetOwnerDocument();
    content->SetClass("cm-javabuild", true);
    list_ = content->AppendChild(document->CreateElement("div"));
    list_->SetClassNames("cm-commit-list tm-scroll");
    list_->SetAttribute("tabindex", "0");
    listen(list_, Rml::EventId::Click, [this](Rml::Event& event) {
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode()) {
            if (e->GetAttribute("data-action")) {
                if (onAction)
                    onAction();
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
                event.StopPropagation();
                if (onRun)
                    onRun(items_[std::size_t(index->Get<int>())].name);
                return;
            }
    });
    listen(list_, Rml::EventId::Keydown, [this](Rml::Event& event) { onKey(event); });
    render();
}

void JavaBuildView::show(std::vector<Item> items, const std::string& note, const std::string& action)
{
    const std::string was = selected_ >= 0 && std::size_t(selected_) < items_.size() ? items_[std::size_t(selected_)].name : "";
    items_ = std::move(items);
    note_ = note;
    action_ = action;
    selected_ = -1;
    for (std::size_t i = 0; i < items_.size(); ++i)
        if (items_[i].name == was)
            selected_ = int(i);
    render();
}

void JavaBuildView::render()
{
    std::string rml;
    if (!note_.empty()) {
        rml += "<div class=\"cm-commit-note tm-body tm-muted\">" + escapeRml(note_);
        if (!action_.empty())
            rml += " <span class=\"cm-commit-group-action tm-caption\" data-action=\"1\">" + escapeRml(action_) + "</span>";
        rml += "</div>";
    }
    std::string group = "\x01";
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        if (item.group != group) {
            group = item.group;
            rml += "<div class=\"cm-commit-group\"><span class=\"tm-label\">" + escapeRml(group) + "</span></div>";
        }
        rml += "<div class=\"cm-commit-row" + std::string(int(i) == selected_ ? " cm-selected" : "") + "\" data-row=\"" +
               std::to_string(i) + "\"><svg class=\"cm-javabuild-icon\" src=\"codeman://icons/run.svg\"/><span class=\"tm-body "
               "cm-commit-name\">" + escapeRml(item.name) + "</span><span class=\"tm-caption tm-faint cm-commit-folder\">" +
               escapeRml(item.description) + "</span></div>";
    }
    list_->SetInnerRML(rml);
}

void JavaBuildView::select(int index)
{
    if (items_.empty())
        return;
    selected_ = std::clamp(index, 0, int(items_.size()) - 1);
    render();
}

void JavaBuildView::focus() { list_->Focus(); }

void JavaBuildView::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    switch (event.GetParameter<int>("key_identifier", 0)) {
    case KI_UP: select(selected_ - 1); break;
    case KI_DOWN: select(selected_ + 1); break;
    case KI_RETURN:
        if (selected_ >= 0 && onRun)
            onRun(items_[std::size_t(selected_)].name);
        break;
    default: return;
    }
    event.StopPropagation();
}

} // namespace cm
