#pragma once

// Event listeners as lambdas: listen(element, Rml::EventId::Click, [](Rml::Event& e) { ... }). The listener lives as
// long as the element (or until removed), so there's nothing to clean up.

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

#include <functional>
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
