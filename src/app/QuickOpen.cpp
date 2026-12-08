#include "QuickOpen.hpp"

#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/components/Inputs.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <utility>

namespace cm {

using namespace Rml::Input;

void QuickOpen::open(std::string title, std::string placeholder, Source source, std::string query,
                     std::function<void()> onCancel)
{
    overlay_.close();
    closing_ = std::make_shared<Closing>();
    closing_->onCancel = std::move(onCancel);
    title_ = std::move(title);
    source_ = std::move(source);
    selected_ = 0;
    const std::string rml = "<div class=\"tm-overlay-panel tm-glass cm-quick\"><div class=\"tm-noise\"/>"
                            "<div class=\"cm-quick-title tm-label tm-muted\">" +
                            escapeRml(title_) +
                            "</div><div id=\"quick-field\"/><div id=\"quick-results\" class=\"cm-quick-results tm-scroll\"/></div>";
    overlay_ = tmui::Overlay::open(app_.context(), rml,
                                   {.bodyClass = "cm-quick-layer",
                                    .closeOnResize = true,
                                    .onClose = [closing = closing_] {
                                        if (!closing->chose && closing->onCancel)
                                            std::exchange(closing->onCancel, nullptr)();
                                    }});
    if (!overlay_.isOpen()) {
        if (closing_->onCancel)
            std::exchange(closing_->onCancel, nullptr)();
        return;
    }
    Rml::ElementDocument* document = overlay_.document();
    results_ = document->GetElementById("quick-results");
    tmui::SearchField field(document->GetElementById("quick-field"), {.placeholder = placeholder, .query = query});
    field.onChange([this](const std::string& text) { search(text); });
    field.onSubmit([this](const std::string&) { choose(selected_); });
    // Up and Down move through the results while typing goes on in the field
    listen(document, Rml::EventId::Keydown, [this](Rml::Event& event) {
        const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
        int by = 0;
        if (key == KI_UP)
            by = -1;
        else if (key == KI_DOWN)
            by = 1;
        else if (key == KI_PRIOR)
            by = -8;
        else if (key == KI_NEXT)
            by = 8;
        else if (key == KI_RETURN || key == KI_NUMPADENTER) {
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
    search(query);
}

void QuickOpen::refresh()
{
    if (!overlay_.isOpen() || !source_)
        return;
    const std::string chosen = selected_ >= 0 && selected_ < int(items_.size()) ? items_[std::size_t(selected_)].text : "";
    items_ = source_(query_);
    selected_ = 0;
    for (std::size_t i = 0; i < items_.size(); ++i)
        if (!chosen.empty() && items_[i].text == chosen && items_[i].enabled) {
            selected_ = int(i);
            break;
        }
    while (selected_ < int(items_.size()) && !items_[std::size_t(selected_)].enabled)
        ++selected_;
    render();
}

void QuickOpen::search(const std::string& query)
{
    query_ = query;
    items_ = source_ ? source_(query) : std::vector<QuickItem>{};
    selected_ = 0;
    while (selected_ < int(items_.size()) && !items_[std::size_t(selected_)].enabled)
        ++selected_;
    render();
}

void QuickOpen::render()
{
    if (!results_)
        return;
    std::string rml;
    std::string section;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const QuickItem& item = items_[i];
        if (item.section != section && !item.section.empty()) {
            section = item.section;
            rml += "<div class=\"cm-quick-section tm-caption tm-faint\">" + escapeRml(section) + "</div>";
        }
        rml += "<div class=\"cm-quick-item" + std::string(int(i) == selected_ ? " cm-selected" : "") +
               std::string(item.enabled ? "" : " cm-disabled") + "\" data-index=\"" + std::to_string(i) +
               "\"><span class=\"tm-body cm-quick-text" + std::string(item.code ? " cm-quick-code" : "") + "\">" + highlightPositions(item.text, item.positions) +
               "</span><span class=\"tm-caption tm-faint cm-quick-detail\">" + escapeRml(item.detail) + "</span></div>";
    }
    if (items_.empty())
        rml = "<div class=\"cm-quick-none tm-body tm-muted\">Nothing found</div>";
    results_->SetInnerRML(rml);
    for (int i = 0; i < results_->GetNumChildren(); ++i) {
        Rml::Element* row = results_->GetChild(i);
        const Rml::Variant* index = row->GetAttribute("data-index");
        if (!index)
            continue;
        const int at = index->Get<int>();
        listen(row, Rml::EventId::Click, [this, at](Rml::Event&) { choose(at); });
        if (at == selected_)
            row->ScrollIntoView(false);
    }
}

void QuickOpen::move(int by)
{
    if (items_.empty())
        return;
    int next = std::clamp(selected_ + by, 0, int(items_.size()) - 1);
    const int step = by > 0 ? 1 : -1;
    while (next >= 0 && next < int(items_.size()) && !items_[std::size_t(next)].enabled)
        next += step;
    if (next < 0 || next >= int(items_.size()))
        return;
    selected_ = next;
    render();
}

void QuickOpen::choose(int index)
{
    if (index < 0 || index >= int(items_.size()) || !items_[std::size_t(index)].enabled)
        return;
    std::function<void()> run = items_[std::size_t(index)].run;
    if (closing_)
        closing_->chose = true;
    overlay_.close();
    // After the overlay is gone, so focus is back where it was when the action runs
    if (run)
        app_.post(std::move(run));
}

} // namespace cm
