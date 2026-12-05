#include "BuildView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <tmui/tmui.hpp>

namespace cm {

namespace {

constexpr std::size_t maxLines = 20000;

} // namespace

BuildView::BuildView(Rml::Element* content)
{
    content->SetInnerRML("<div class=\"cm-build-log tm-scroll\" tabindex=\"0\"/>");
    log_ = content->GetChild(0);
    const std::weak_ptr<char> alive = alive_;
    listen(log_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != log_; e = e->GetParentNode())
            if (const Rml::Variant* problem = e->GetAttribute("data-problem")) {
                if (onOpen)
                    onOpen(problem->Get<int>());
                return;
            }
    });
}

void BuildView::focus() { log_->Focus(); }

void BuildView::clear()
{
    while (log_->GetNumChildren() > 0)
        log_->RemoveChild(log_->GetChild(0));
    lines_ = 0;
}

void BuildView::addLine(const std::string& text, int problem, const std::string& tone, bool clickable)
{
    // Follow the end, unless the user scrolled up to read
    const bool atEnd = log_->GetScrollTop() + log_->GetClientHeight() >= log_->GetScrollHeight() - 4.f;
    if (lines_ >= maxLines)
        log_->RemoveChild(log_->GetChild(0));
    else
        ++lines_;
    Rml::ElementPtr div = log_->GetOwnerDocument()->CreateElement("div");
    std::string classes = "cm-build-line tm-body";
    if (!tone.empty())
        classes += " cm-build-" + tone;
    if (clickable) {
        classes += " cm-build-link";
        div->SetAttribute("data-problem", problem);
    }
    div->SetClassNames(classes);
    div->SetInnerRML(text.empty() ? "&nbsp;" : escapeRml(text));
    log_->AppendChild(std::move(div));
    if (atEnd)
        log_->SetScrollTop(log_->GetScrollHeight());
}

} // namespace cm
