#include "OutputView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <tmui/components/Inputs.hpp>
#include <tmui/tmui.hpp>

namespace cm {

namespace {

constexpr std::size_t maxLines = 20000;

} // namespace

OutputView::OutputView(Rml::Element* content, bool input, const std::string& placeholder)
{
    content->SetInnerRML("<div class=\"cm-output-log tm-scroll\" tabindex=\"0\"/>");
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
    if (input) {
        Rml::ElementPtr row = content->GetOwnerDocument()->CreateElement("div");
        row->SetClassNames("cm-output-input-row");
        Rml::Element* rowElement = content->AppendChild(std::move(row));
        tmui::TextField field(rowElement, {.placeholder = placeholder.empty() ? "Input for the program: Enter sends a line" : placeholder,
                                           .size = tmui::Size::Small, .leadingIcon = "chevron-right"});
        input_ = field.element();
        field.onSubmit([this, alive, field](const std::string& text) mutable {
            if (alive.expired())
                return;
            field.setValue("");
            if (onInput)
                onInput(text);
        });
        setInputEnabled(false);
    }
}

void OutputView::focus() { log_->Focus(); }

void OutputView::focusInput()
{
    if (input_)
        tmui::TextField(input_).focus();
}

void OutputView::setInputEnabled(bool enabled)
{
    if (input_)
        tmui::TextField(input_).setDisabled(!enabled);
}

void OutputView::clear()
{
    while (log_->GetNumChildren() > 0)
        log_->RemoveChild(log_->GetChild(0));
    lines_ = 0;
}

void OutputView::addLine(const std::string& text, int problem, const std::string& tone, bool clickable)
{
    // Follow the end, unless the user scrolled up to read
    const bool atEnd = log_->GetScrollTop() + log_->GetClientHeight() >= log_->GetScrollHeight() - 4.f;
    if (lines_ >= maxLines)
        log_->RemoveChild(log_->GetChild(0));
    else
        ++lines_;
    Rml::ElementPtr div = log_->GetOwnerDocument()->CreateElement("div");
    std::string classes = "cm-output-line tm-body";
    if (!tone.empty())
        classes += " cm-output-" + tone;
    if (clickable) {
        classes += " cm-output-link";
        div->SetAttribute("data-problem", problem);
    }
    div->SetClassNames(classes);
    div->SetInnerRML(text.empty() ? "&nbsp;" : escapeRml(text));
    log_->AppendChild(std::move(div));
    if (atEnd)
        log_->SetScrollTop(log_->GetScrollHeight());
}

bool OutputView::hasLine(const std::string& text) const
{
    const std::string rml = text.empty() ? "&nbsp;" : escapeRml(text);
    for (int i = 0; i < log_->GetNumChildren(); ++i)
        if (log_->GetChild(i)->GetInnerRML() == rml)
            return true;
    return false;
}

} // namespace cm
