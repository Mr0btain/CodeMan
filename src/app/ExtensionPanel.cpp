#include "ExtensionPanel.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core.h>
#include <tmui/components/Button.hpp>
#include <tmui/components/Containers.hpp>
#include <tmui/components/Feedback.hpp>
#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace cm {

namespace {

/** Only the kit's own icons: a path would load whatever file it names */
std::string kitIcon(const std::string& name)
{
    const bool ok = !name.empty() && name.size() <= 64 && std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return std::islower(c) || std::isdigit(c) || c == '-';
    });
    return ok ? name : std::string();
}

Rml::Element* addDiv(Rml::Element* parent, const std::string& classes)
{
    Rml::ElementPtr div = parent->GetOwnerDocument()->CreateElement("div");
    div->SetClassNames(classes);
    return parent->AppendChild(std::move(div));
}

/** The classes for a layout's gap and alignment */
std::string layoutClasses(const PanelElement& e)
{
    std::string gap = e.attr("gap", "medium");
    if (gap != "none" && gap != "small" && gap != "medium" && gap != "large")
        gap = "medium";
    std::string classes = " cm-panel-gap-" + gap;
    const std::string align = e.attr("align");
    if (align == "start" || align == "center" || align == "end" || align == "between")
        classes += " cm-panel-align-" + align;
    if (e.attr("wrap") == "true")
        classes += " cm-panel-wrap";
    return classes;
}

tmui::Variant variantOf(const std::string& name)
{
    if (name == "secondary")
        return tmui::Variant::Secondary;
    if (name == "ghost")
        return tmui::Variant::Ghost;
    if (name == "danger")
        return tmui::Variant::Danger;
    return tmui::Variant::Primary;
}

tmui::ToneName toneOf(const std::string& name)
{
    if (name == "success")
        return tmui::ToneName::Success;
    if (name == "warning")
        return tmui::ToneName::Warning;
    if (name == "danger" || name == "error")
        return tmui::ToneName::Danger;
    if (name == "neutral")
        return tmui::ToneName::Neutral;
    return tmui::ToneName::Accent;
}

tmui::NoticeKind kindOf(const std::string& name)
{
    if (name == "success")
        return tmui::NoticeKind::Success;
    if (name == "warning")
        return tmui::NoticeKind::Warning;
    if (name == "error")
        return tmui::NoticeKind::Error;
    return tmui::NoticeKind::Info;
}

bool isTrue(const std::string& value)
{
    return value == "true" || value == "1" || value == "yes";
}

/** Whether the keyboard focus is in [element] */
bool hasFocus(Rml::Element* element)
{
    Rml::Context* context = element ? element->GetContext() : nullptr;
    for (Rml::Element* e = context ? context->GetFocusElement() : nullptr; e; e = e->GetParentNode())
        if (e == element)
            return true;
    return false;
}

} // namespace

ExtensionPanel::ExtensionPanel(Rml::Element* content, Send send) : send_(std::move(send))
{
    root_ = addDiv(content, "cm-panel tm-scroll");
}

std::string ExtensionPanel::set(std::shared_ptr<const PanelNode> markup, nlohmann::json data)
{
    PanelElement rendered;
    if (std::string error = renderPanel(*markup, data, rendered); !error.empty())
        return error;
    markup_ = std::move(markup);
    data_ = std::move(data);
    rendered_ = std::move(rendered);
    fieldValues_.clear();
    clear();
    build(rendered_, root_);
    return {};
}

std::string ExtensionPanel::update(nlohmann::json data)
{
    if (!markup_)
        return "the window has no markup yet: set-panel first";
    PanelElement rendered;
    if (std::string error = renderPanel(*markup_, data, rendered); !error.empty())
        return error;
    // The field being typed in, to keep
    std::string focusedName, typed;
    Rml::ElementList fields;
    root_->QuerySelectorAll(fields, "[data-panel-field]");
    for (Rml::Element* field : fields)
        if (hasFocus(field)) {
            focusedName = field->GetAttribute<Rml::String>("data-panel-field", "");
            typed = tmui::TextField(field).value();
        }
    const std::map<std::string, std::string> before = fieldValues_;
    data_ = std::move(data);
    rendered_ = std::move(rendered);
    clear();
    build(rendered_, root_);
    if (!focusedName.empty()) {
        fields.clear();
        root_->QuerySelectorAll(fields, "[data-panel-field]");
        for (Rml::Element* field : fields)
            if (field->GetAttribute<Rml::String>("data-panel-field", "") == focusedName) {
                tmui::TextField text(field);
                // The extension didn't change it: what's typed stays
                const auto was = before.find(focusedName);
                const auto now = fieldValues_.find(focusedName);
                if (was != before.end() && now != fieldValues_.end() && was->second == now->second)
                    text.setValue(typed);
                text.focus();
                break;
            }
    }
    return {};
}

void ExtensionPanel::showMessage(const std::string& title, const std::string& text)
{
    markup_.reset();
    rendered_ = {};
    fieldValues_.clear();
    clear();
    tmui::EmptyState(root_, {.title = title, .message = text, .icon = "tool"});
}

void ExtensionPanel::clear()
{
    while (root_->GetNumChildren() > 0)
        root_->RemoveChild(root_->GetChild(0));
}

void ExtensionPanel::build(const PanelElement& e, Rml::Element* parent)
{
    const std::string& tag = e.tag;
    // What an element sends: its on-* name, with a value
    auto sender = [this](const std::string& name, bool merge = false) {
        return [this, name, merge](const std::string& value) {
            if (!name.empty() && send_)
                send_(name, value, merge);
        };
    };
    if (tag == "column" || tag == "row") {
        Rml::Element* box = addDiv(parent, "cm-panel-" + tag + layoutClasses(e));
        for (const PanelElement& child : e.children)
            build(child, box);
    } else if (tag == "text") {
        const std::string style = e.attr("style", "body");
        std::string classes = style == "title"     ? "tm-subtitle"
                              : style == "caption" ? "tm-caption"
                              : style == "label"   ? "tm-label"
                              : style == "code"    ? "tm-body cm-panel-code"
                                                   : "tm-body";
        const std::string tone = e.attr("tone");
        if (tone == "muted" || tone == "faint")
            classes += " tm-" + tone;
        else if (tone == "error" || tone == "warning" || tone == "success" || tone == "accent")
            classes += " cm-panel-tone-" + tone;
        Rml::Element* text = addDiv(parent, classes + " cm-panel-text");
        text->SetInnerRML(escapeRml(e.text));
    } else if (tag == "button") {
        // Small, as the rest of the IDE's controls
        tmui::Button button(parent, e.text, {.variant = variantOf(e.attr("variant")), .size = tmui::Size::Small,
                                             .icon = kitIcon(e.attr("icon"))});
        if (isTrue(e.attr("disabled")))
            button.setAttribute("disabled", "true");
        auto send = sender(e.attr("on-click"));
        button.onClick([send, value = e.attr("value")] { send(value); });
    } else if (tag == "field") {
        const std::string name = e.attr("name");
        const std::string value = e.attr("value");
        tmui::TextField field(parent, {.label = e.attr("label"), .placeholder = e.attr("placeholder"), .value = value,
                                       .disabled = isTrue(e.attr("disabled")), .size = tmui::Size::Small});
        if (!name.empty()) {
            field.setAttribute("data-panel-field", name);
            fieldValues_[name] = value;
        }
        field.onChange(sender(e.attr("on-change"), true));
        field.onSubmit(sender(e.attr("on-submit")));
    } else if (tag == "checkbox" || tag == "switch") {
        const bool checked = isTrue(e.attr("checked"));
        tmui::Toggle toggle = tag == "checkbox" ? tmui::Toggle(tmui::Checkbox(parent, e.attr("label"), checked))
                                                : tmui::Toggle(tmui::Switch(parent, checked, e.attr("label")));
        toggle.setDisabled(isTrue(e.attr("disabled")));
        auto send = sender(e.attr("on-change"));
        toggle.onChange([send](bool on) { send(on ? "true" : "false"); });
    } else if (tag == "dropdown") {
        std::vector<tmui::Option> options;
        for (const PanelElement& option : e.children)
            options.push_back({.value = option.attr("value"), .label = option.text});
        tmui::DropdownOptions settings;
        if (!e.attr("placeholder").empty())
            settings.placeholder = e.attr("placeholder");
        settings.disabled = isTrue(e.attr("disabled"));
        settings.size = tmui::Size::Small;
        tmui::Dropdown dropdown(parent, options, e.attr("value"), settings);
        dropdown.onSelect(sender(e.attr("on-change")));
    } else if (tag == "item") {
        tmui::ListRow row(parent, {.title = e.attr("title"), .subtitle = e.attr("detail"), .icon = kitIcon(e.attr("icon")),
                                   .selected = isTrue(e.attr("selected")), .disabled = isTrue(e.attr("disabled"))});
        if (!e.attr("on-click").empty()) {
            auto send = sender(e.attr("on-click"));
            row.onClick([send, value = e.attr("value")] { send(value); });
        }
        for (const PanelElement& child : e.children)
            build(child, row.element());
    } else if (tag == "notice") {
        tmui::Notice(parent, e.text, kindOf(e.attr("kind")), e.attr("title"));
    } else if (tag == "badge") {
        tmui::Badge(parent, e.text, {.tone = toneOf(e.attr("tone"))});
    } else if (tag == "progress") {
        const std::string value = e.attr("value");
        std::optional<float> progress;
        if (!value.empty())
            progress = std::clamp(float(std::atof(value.c_str())), 0.f, 1.f);
        tmui::ProgressBar(parent, progress);
    } else if (tag == "separator") {
        addDiv(parent, "cm-panel-separator");
    } else if (tag == "empty") {
        // No action name: the kit runs the app's own handler for one. The button sends on-action instead
        tmui::EmptyState empty(parent, {.title = e.attr("title"), .message = e.attr("text"), .icon = kitIcon(e.attr("icon")),
                                        .actionText = e.attr("action")});
        auto send = sender(e.attr("on-action"));
        empty.onAction([send] { send(""); });
    }
}

} // namespace cm
