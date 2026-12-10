#pragma once

// Event listeners as lambdas: listen(element, Rml::EventId::Click, [](Rml::Event& e) { ... }). The listener lives as
// long as the element (or until removed), so there's nothing to clean up.

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>

namespace cm {

namespace detail {
class FunctionListener final : public Rml::EventListener {
public:
    explicit FunctionListener(std::function<void(Rml::Event&)> handler) : handler_(std::move(handler)) {}
    void ProcessEvent(Rml::Event& event) override { handler_(event); }
    void OnDetach(Rml::Element*) override { delete this; }

private:
    std::function<void(Rml::Event&)> handler_;
};
} // namespace detail

inline void listen(Rml::Element* element, Rml::EventId event, std::function<void(Rml::Event&)> handler, bool capture = false)
{
    if (element)
        element->AddEventListener(event, new detail::FunctionListener(std::move(handler)), capture);
}

/**
 * A double click on [element] or inside it: the second left press within half a second of the first, near the same
 * place. Use this, not Rml::EventId::Dblclick, for lists: RmlUi counts a double click only when both presses land on
 * the same element, and a list that redraws its rows on the first click (to show the selection) gives the second
 * press a new one, so RmlUi's never comes. [handler] gets the second press's mousedown.
 *
 * It listens in the capture phase, so it runs before the element's own mousedown handlers: those often select a row
 * and draw the rows again, which deletes the pressed element, and [handler] may still read event.GetTargetElement().
 * A handler that acts calls event.StopPropagation(), so those handlers don't run on what it may have redrawn
 */
inline void listenDoubleClick(Rml::Element* element, std::function<void(Rml::Event&)> handler)
{
    struct Last {
        std::chrono::steady_clock::time_point at{};
        float x = -1000.f, y = -1000.f;
    };
    auto last = std::make_shared<Last>();
    listen(element, Rml::EventId::Mousedown, [last, handler = std::move(handler)](Rml::Event& event) {
        if (event.GetParameter<int>("button", 0) != 0)
            return;
        const auto now = std::chrono::steady_clock::now();
        const float x = event.GetParameter<float>("mouse_x", 0.f), y = event.GetParameter<float>("mouse_y", 0.f);
        const bool second = now - last->at < std::chrono::milliseconds(500) && std::abs(x - last->x) <= 6.f &&
                            std::abs(y - last->y) <= 6.f;
        if (second) {
            *last = Last{}; // a third press starts over
            handler(event);
        } else {
            *last = {now, x, y};
        }
    }, true);
}

/** Text made safe to put in RML: & < > " escaped */
inline std::string escapeRml(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

/** [text] as RML with the bytes at [positions] (sorted) wrapped in <span class="cm-match"> */
inline std::string highlightPositions(std::string_view text, const std::vector<int>& positions)
{
    std::string out;
    std::size_t next = 0;
    bool open = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const bool matched = next < positions.size() && positions[next] == int(i);
        if (matched)
            ++next;
        if (matched != open) {
            out += matched ? "<span class=\"cm-match\">" : "</span>";
            open = matched;
        }
        out += escapeRml(text.substr(i, 1));
    }
    if (open)
        out += "</span>";
    return out;
}

} // namespace cm
