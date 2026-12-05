#include "Tooltips.hpp"

#include "Timers.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <chrono>
#include <memory>

namespace cm {

namespace {

std::string px(float value) { return std::to_string(int(value)) + "px"; }

} // namespace

Tooltips::Tooltips(Timers& timers, Rml::ElementDocument* document) : timers_(timers), document_(document)
{
    Rml::ElementPtr label = document_->CreateElement("div");
    label->SetClassNames("cm-tooltip tm-caption cm-hidden");
    label_ = document_->AppendChild(std::move(label));
}

void Tooltips::attach(Rml::Element* element, std::function<std::string()> text, Side side)
{
    if (!element)
        return;
    auto shared = std::make_shared<std::function<std::string()>>(std::move(text));
    const std::weak_ptr<char> alive = alive_;
    listen(element, Rml::EventId::Mouseover, [this, element, shared, side, alive](Rml::Event&) {
        if (alive.expired() || shownFor_ == element)
            return;
        timers_.restart(timer_, std::chrono::milliseconds(shownFor_ ? 50 : 600), [this, element, shared, side, alive] {
            // Still hovered? The element may have been taken out of the document since
            if (!alive.expired() && element->GetOwnerDocument() == document_ && element->IsPseudoClassSet("hover"))
                show(element, (*shared)(), side);
        });
    });
    listen(element, Rml::EventId::Mouseout, [this, element, alive](Rml::Event& event) {
        // Mouseout bubbles from children; only leaving the element itself counts
        if (!alive.expired() && event.GetTargetElement() == element)
            hide();
    });
    listen(element, Rml::EventId::Mousedown, [this, alive](Rml::Event&) {
        if (!alive.expired())
            hide();
    });
}

void Tooltips::hide()
{
    timers_.cancel(timer_);
    timer_ = 0;
    shownFor_ = nullptr;
    label_->SetClass("cm-hidden", true);
}

void Tooltips::show(Rml::Element* element, const std::string& text, Side side)
{
    if (text.empty())
        return;
    label_->SetInnerRML(escapeRml(text));
    label_->SetClass("cm-hidden", false);
    shownFor_ = element;
    // Lay the label out at its size before placing it
    document_->UpdateDocument();
    const Rml::Vector2f at = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::Vector2f own = label_->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::Vector2f window = document_->GetBox().GetSize(Rml::BoxArea::Border);
    const float gap = 6.f * document_->GetContext()->GetDensityIndependentPixelRatio();
    float x = 0, y = 0;
    switch (side) {
    case Side::Right:
        x = at.x + size.x + gap;
        y = at.y + (size.y - own.y) / 2;
        break;
    case Side::Left:
        x = at.x - own.x - gap;
        y = at.y + (size.y - own.y) / 2;
        break;
    case Side::Below:
        x = at.x + (size.x - own.x) / 2;
        y = at.y + size.y + gap;
        break;
    case Side::Above:
        x = at.x + (size.x - own.x) / 2;
        y = at.y - own.y - gap;
        break;
    }
    x = std::clamp(x, gap, std::max(gap, window.x - own.x - gap));
    y = std::clamp(y, gap, std::max(gap, window.y - own.y - gap));
    label_->SetProperty("left", px(x));
    label_->SetProperty("top", px(y));
}

} // namespace cm
