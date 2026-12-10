#include "ToolWindows.hpp"

#include "Tooltips.hpp"
#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/Window.hpp>
#include <tmui/components/Button.hpp>
#include <tmui/components/Menu.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <cmath>

namespace cm {

namespace {

constexpr Dock allDocks[] = {Dock::Left, Dock::Bottom, Dock::Right};

const char* dockTitle(Dock dock)
{
    switch (dock) {
    case Dock::Left:
        return "Left";
    case Dock::Bottom:
        return "Bottom";
    case Dock::Right:
        return "Right";
    }
    return "";
}

Dock dockFromName(const std::string& name, Dock fallback)
{
    for (Dock dock : allDocks)
        if (name == dockName(dock))
            return dock;
    return fallback;
}

std::string iconSource(const std::string& icon)
{
    if (icon.find('/') != std::string::npos || icon.find('.') != std::string::npos)
        return icon;
    return "tm://icons/" + icon + ".svg";
}

Rml::Element* addDiv(Rml::Element* parent, const char* classes)
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    return parent->AppendChild(std::move(element));
}

struct Rect {
    float x0, y0, x1, y1;
};

Rect rectOf(Rml::Element* element)
{
    const Rml::Vector2f at = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
}

} // namespace

const char* dockName(Dock dock)
{
    switch (dock) {
    case Dock::Left:
        return "left";
    case Dock::Bottom:
        return "bottom";
    case Dock::Right:
        return "right";
    }
    return "left";
}

ToolWindows::ToolWindows(tmui::App& app, Tooltips& tooltips, Rml::ElementDocument* document)
    : app_(app), tooltips_(tooltips), document_(document)
{
    groups_[int(Dock::Left)] = document_->GetElementById("stripe-left-top");
    groups_[int(Dock::Bottom)] = document_->GetElementById("stripe-left-bottom");
    groups_[int(Dock::Right)] = document_->GetElementById("stripe-right-top");
    const float defaults[] = {280.f, 240.f, 320.f};
    for (Dock dock : allDocks) {
        Panel& panel = docks_[int(dock)];
        panel.root = document_->GetElementById(std::string(dockName(dock)) + "-panel");
        panel.splitter = document_->GetElementById(std::string(dockName(dock)) + "-splitter");
        panel.header = addDiv(panel.root, "cm-tool-header");
        panel.body = addDiv(panel.root, "cm-tool-body");
        panel.size = defaults[int(dock)];
        setPanelVisible(dock, false);
        applySize(dock);

        on(panel.splitter, int(Rml::EventId::Drag), [this, dock](Rml::Event& event) {
            const Rect r = rectOf(docks_[int(dock)].root);
            const float x = event.GetParameter<float>("mouse_x", 0.f), y = event.GetParameter<float>("mouse_y", 0.f);
            const float px = dock == Dock::Left ? x - r.x0 : dock == Dock::Right ? r.x1 - x : r.y1 - y;
            setSize(dock, px / app_.window().dpRatio());
        });
        on(panel.splitter, int(Rml::EventId::Dragend), [this](Rml::Event&) { changed(); });
    }
}

ToolWindows::~ToolWindows() = default;

void ToolWindows::on(Rml::Element* element, int event, std::function<void(Rml::Event&)> handler)
{
    listen(element, Rml::EventId(event), [alive = std::weak_ptr<char>(alive_), handler = std::move(handler)](Rml::Event& e) {
        if (!alive.expired())
            handler(e);
    });
}

ToolWindows::Window* ToolWindows::find(const std::string& id)
{
    const auto it = windows_.find(id);
    return it == windows_.end() ? nullptr : it->second.get();
}

const ToolWindows::Window* ToolWindows::find(const std::string& id) const
{
    const auto it = windows_.find(id);
    return it == windows_.end() ? nullptr : it->second.get();
}

std::vector<std::string> ToolWindows::ids() const
{
    std::vector<const Window*> all;
    for (const auto& [id, w] : windows_)
        all.push_back(w.get());
    std::sort(all.begin(), all.end(), [](const Window* a, const Window* b) {
        return a->dock != b->dock ? int(a->dock) < int(b->dock) : a->order < b->order;
    });
    std::vector<std::string> out;
    for (const Window* w : all)
        out.push_back(w->spec.id);
    return out;
}

const ToolWindowSpec* ToolWindows::spec(const std::string& id) const
{
    const Window* w = find(id);
    return w ? &w->spec : nullptr;
}

Rml::Element* ToolWindows::content(const std::string& id) const
{
    const Window* w = find(id);
    return w ? w->content : nullptr;
}

std::vector<ToolWindows::Window*> ToolWindows::inDock(Dock dock)
{
    std::vector<Window*> out;
    for (auto& [id, w] : windows_)
        if (w->dock == dock)
            out.push_back(w.get());
    std::sort(out.begin(), out.end(), [](const Window* a, const Window* b) { return a->order < b->order; });
    return out;
}

void ToolWindows::renumber(Dock dock)
{
    int order = 0;
    for (Window* w : inDock(dock))
        w->order = order++;
}

void ToolWindows::add(ToolWindowSpec spec)
{
    auto window = std::make_unique<Window>();
    Window& w = *window;
    w.spec = std::move(spec);
    w.dock = w.spec.dock;
    w.order = added_++;
    const std::string id = w.spec.id;

    Panel& panel = docks_[int(w.dock)];
    w.content = addDiv(panel.body, "cm-tool-content cm-hidden");
    if (w.spec.create)
        w.spec.create(w.content);

    // Its button. Elements stay put while their events run; moving between bars happens after (see moveTo)
    Rml::ElementPtr button = document_->CreateElement("div");
    button->SetClassNames("cm-stripe-button");
    button->SetAttribute("data-tool", id);
    button->SetInnerRML("<svg class=\"cm-stripe-icon\" src=\"" + escapeRml(iconSource(w.spec.icon)) +
                        "\"/><span class=\"cm-stripe-dot\"/>");
    Rml::Element* b = groups_[int(w.dock)]->AppendChild(std::move(button));
    tooltips_.attach(b, [this, id] {
        const Window* w = find(id);
        if (!w)
            return std::string();
        const std::string keys = shortcutText && !w->spec.command.empty() ? shortcutText(w->spec.command) : "";
        return keys.empty() ? w->spec.title : w->spec.title + "   " + keys;
    }, Tooltips::Side::Right);
    on(b, int(Rml::EventId::Click), [this, id](Rml::Event&) {
        // A release after a drag clicks too (before the drag ends): only a press that stayed put toggles
        if (!(dragMoved_ && dragging_ == id))
            toggle(id);
    });
    on(b, int(Rml::EventId::Mousedown), [this, id, b](Rml::Event& event) {
        dragMoved_ = false;
        if (event.GetParameter<int>("button", 0) == 1) {
            tooltips_.hide();
            buttonMenu(id, b);
        }
    });
    on(b, int(Rml::EventId::Dragstart), [this, id](Rml::Event& event) {
        dragging_ = id;
        dragX_ = event.GetParameter<float>("mouse_x", 0.f);
        dragY_ = event.GetParameter<float>("mouse_y", 0.f);
        dragMoved_ = false;
    });
    on(b, int(Rml::EventId::Drag), [this, id](Rml::Event& event) {
        const float x = event.GetParameter<float>("mouse_x", 0.f), y = event.GetParameter<float>("mouse_y", 0.f);
        if (std::hypot(x - dragX_, y - dragY_) > 4.f * app_.window().dpRatio())
            dragMoved_ = true;
        if (dragMoved_)
            dragTo(id, x, y, false);
    });
    on(b, int(Rml::EventId::Dragend), [this, id](Rml::Event& event) {
        const float x = event.GetParameter<float>("mouse_x", 0.f), y = event.GetParameter<float>("mouse_y", 0.f);
        if (dragMoved_)
            dragTo(id, x, y, true);
        for (Rml::Element* g : groups_)
            g->SetClass("cm-drop", false);
    });
    w.button = b;
    windows_[id] = std::move(window);
    renderBars();
}

bool ToolWindows::visible(const std::string& id) const
{
    const Window* w = find(id);
    if (!w)
        return false;
    const Panel& panel = docks_[int(w->dock)];
    return panel.visible && panel.active == id;
}

bool ToolWindows::focused(const std::string& id) const
{
    const Window* w = find(id);
    if (!w || !visible(id))
        return false;
    for (Rml::Element* e = document_->GetContext()->GetFocusElement(); e; e = e->GetParentNode())
        if (e == w->content)
            return true;
    return false;
}

void ToolWindows::show(const std::string& id, bool focus)
{
    Window* w = find(id);
    if (!w || !w->available)
        return;
    Panel& panel = docks_[int(w->dock)];
    if (panel.active != id) {
        if (Window* old = find(panel.active))
            old->content->SetClass("cm-hidden", true);
        panel.active = id;
    }
    w->content->SetClass("cm-hidden", false);
    const bool wasVisible = panel.visible;
    setPanelVisible(w->dock, true);
    renderHeader(w->dock);
    renderBars();
    if (focus && w->spec.focus)
        w->spec.focus();
    if (!wasVisible || focus)
        changed();
}

void ToolWindows::hide(const std::string& id)
{
    Window* w = find(id);
    if (!w || !visible(id))
        return;
    const bool hadFocus = focused(id);
    setPanelVisible(w->dock, false);
    renderBars();
    if (hadFocus && onFocusEditor)
        onFocusEditor();
    changed();
}

void ToolWindows::toggle(const std::string& id)
{
    if (visible(id))
        hide(id);
    else
        show(id, true);
}

void ToolWindows::activate(const std::string& id)
{
    if (!visible(id))
        show(id, true);
    else if (focused(id))
        hide(id);
    else if (const Window* w = find(id); w && w->spec.focus)
        w->spec.focus();
    else
        hide(id);
}

void ToolWindows::hideAll()
{
    for (Dock dock : allDocks)
        if (docks_[int(dock)].visible)
            hide(docks_[int(dock)].active);
}

Dock ToolWindows::dock(const std::string& id) const
{
    const Window* w = find(id);
    return w ? w->dock : Dock::Left;
}

void ToolWindows::moveTo(const std::string& id, Dock dock, int index)
{
    Window* w = find(id);
    if (!w)
        return;
    const Dock from = w->dock;
    const bool wasVisible = visible(id);
    if (wasVisible)
        hide(id);
    if (docks_[int(from)].active == id)
        docks_[int(from)].active.clear();

    std::vector<Window*> list;
    for (Window* other : inDock(dock))
        if (other != w)
            list.push_back(other);
    const std::size_t at = index < 0 ? list.size() : std::min(list.size(), std::size_t(index));
    list.insert(list.begin() + std::ptrdiff_t(at), w);
    w->dock = dock;
    for (std::size_t i = 0; i < list.size(); ++i)
        list[i]->order = int(i);
    renumber(from);
    w->onBar = true;

    // The content goes to the new panel; the button moves once its own events are done
    if (w->content->GetParentNode() != docks_[int(dock)].body) {
        w->content->SetClass("cm-hidden", true);
        Rml::ElementPtr content = w->content->GetParentNode()->RemoveChild(w->content);
        docks_[int(dock)].body->AppendChild(std::move(content));
    }
    renderHeader(from);
    if (wasVisible)
        show(id, false);
    renderBars();
    changed();
}

void ToolWindows::removeFromBar(const std::string& id)
{
    Window* w = find(id);
    if (!w)
        return;
    hide(id);
    w->onBar = false;
    renderBars();
    changed();
}

bool ToolWindows::onBar(const std::string& id) const
{
    const Window* w = find(id);
    return w && w->onBar;
}

void ToolWindows::restoreButtons()
{
    for (auto& [id, w] : windows_)
        w->onBar = true;
    renderBars();
    changed();
}

void ToolWindows::setAvailable(const std::string& id, bool available)
{
    Window* w = find(id);
    if (!w || w->available == available)
        return;
    if (!available)
        hide(id);
    w->available = available;
    renderBars();
}

bool ToolWindows::available(const std::string& id) const
{
    const Window* w = find(id);
    return w && w->available;
}

void ToolWindows::setBadge(const std::string& id, bool badge)
{
    if (Window* w = find(id); w && w->badge != badge) {
        w->badge = badge;
        w->button->SetClass("cm-badge", badge);
    }
}

void ToolWindows::setTitle(const std::string& id, const std::string& title)
{
    Window* w = find(id);
    if (!w || w->spec.title == title)
        return;
    w->spec.title = title;
    if (docks_[int(w->dock)].active == id)
        renderHeader(w->dock);
}

void ToolWindows::setViews(const std::string& id, std::vector<std::string> views)
{
    Window* w = find(id);
    if (!w)
        return;
    w->spec.views = std::move(views);
    if (docks_[int(w->dock)].active == id)
        renderHeader(w->dock);
}

void ToolWindows::setSize(Dock dock, float size)
{
    const float lo = dock == Dock::Bottom ? 80.f : 160.f;
    docks_[int(dock)].size = std::clamp(size, lo, 900.f);
    applySize(dock);
}

void ToolWindows::applySize(Dock dock)
{
    const Panel& panel = docks_[int(dock)];
    panel.root->SetProperty(dock == Dock::Bottom ? "height" : "width", std::to_string(int(panel.size)) + "dp");
}

void ToolWindows::setPanelVisible(Dock dock, bool visible)
{
    Panel& panel = docks_[int(dock)];
    panel.visible = visible;
    panel.root->SetClass("cm-hidden", !visible);
    panel.splitter->SetClass("cm-hidden", !visible);
}

Rml::Element* ToolWindows::group(Dock dock) const { return groups_[int(dock)]; }

void ToolWindows::renderBars()
{
    for (Dock dock : allDocks) {
        Rml::Element* g = group(dock);
        const std::vector<Window*> list = inDock(dock);
        // Put the buttons in order, moving only those out of place, so a button whose click is running stays
        bool inOrder = int(list.size()) == g->GetNumChildren();
        for (std::size_t i = 0; inOrder && i < list.size(); ++i)
            inOrder = g->GetChild(int(i)) == list[i]->button;
        if (!inOrder) {
            if (tooltips_.shownFor())
                tooltips_.hide();
            for (Window* w : list) {
                Rml::ElementPtr button = w->button->GetParentNode()->RemoveChild(w->button);
                g->AppendChild(std::move(button));
            }
        }
        for (Window* w : list) {
            w->button->SetClass("cm-hidden", !w->onBar || !w->available);
            w->button->SetClass("cm-selected", visible(w->spec.id));
            w->button->SetClass("cm-badge", w->badge);
        }
    }
}

void ToolWindows::renderHeader(Dock dock)
{
    Panel& panel = docks_[int(dock)];
    panel.header->SetInnerRML("");
    const Window* w = find(panel.active);
    if (!w)
        return;
    const std::string id = w->spec.id;

    Rml::Element* title = addDiv(panel.header, "cm-tool-title");
    std::string rml = "<span class=\"tm-label\">" + escapeRml(w->spec.views.empty() || !w->spec.view ? w->spec.title : w->spec.view()) + "</span>";
    if (!w->spec.views.empty()) {
        rml += "<svg class=\"cm-tool-title-chevron\" src=\"tm://icons/chevron-down.svg\"/>";
        title->SetClass("cm-has-views", true);
        on(title, int(Rml::EventId::Click), [this, id, dock, title](Rml::Event&) {
            const Window* w = find(id);
            if (!w)
                return;
            std::vector<tmui::MenuItem> items;
            const std::string current = w->spec.view ? w->spec.view() : "";
            for (const std::string& view : w->spec.views)
                items.push_back({.text = view, .onClick = [this, id, view, dock] {
                                     if (const Window* w = find(id); w && w->spec.setView) {
                                         w->spec.setView(view);
                                         renderHeader(dock);
                                     }
                                 },
                                 .selected = view == current});
            tmui::openMenu(title, std::move(items), {.offsetY = 2.f, .minWidth = 180.f});
        });
    }
    title->SetInnerRML(rml);
    addDiv(panel.header, "cm-spacer");

    tmui::IconButtonOptions small{.variant = tmui::Variant::Ghost, .size = tmui::Size::Small};
    for (const ToolAction& action : w->spec.actions) {
        tmui::IconButton button(panel.header, iconSource(action.icon), action.label, small);
        button.onClick(action.run);
        tooltips_.attach(button.element(), [label = action.label] { return label; }, Tooltips::Side::Below);
    }
    tmui::IconButton more(panel.header, "more-vertical", "Options", small);
    Rml::Element* moreElement = more.element();
    more.onClick([this, id, moreElement] { buttonMenu(id, moreElement); });
    tooltips_.attach(moreElement, [] { return std::string("Options"); }, Tooltips::Side::Below);
    tmui::IconButton hideButton(panel.header, "minus", "Hide", small);
    hideButton.onClick([this, id] { hide(id); });
    tooltips_.attach(hideButton.element(), [this, id] {
        const Window* w = find(id);
        const std::string keys = w && shortcutText && !w->spec.command.empty() ? shortcutText(w->spec.command) : "";
        return keys.empty() ? std::string("Hide") : "Hide   " + keys;
    }, Tooltips::Side::Below);
}

void ToolWindows::buttonMenu(const std::string& id, Rml::Element* anchor)
{
    const Window* w = find(id);
    if (!w)
        return;
    std::vector<tmui::MenuItem> items;
    for (Dock dock : allDocks) {
        if (dock == w->dock)
            continue;
        items.push_back({.text = std::string("Move to ") + dockTitle(dock),
                         .onClick = [this, id, dock] { moveTo(id, dock); }});
    }
    items.push_back({.text = visible(id) ? "Hide" : "Show",
                     .onClick = [this, id] { visible(id) ? hide(id) : show(id, true); },
                     .icon = visible(id) ? "eye-off" : "eye"});
    items.push_back({.text = "Remove from Sidebar", .onClick = [this, id] { removeFromBar(id); }, .enabled = w->onBar});
    tmui::openMenu(anchor, std::move(items), {.offsetY = 2.f, .minWidth = 200.f});
}

void ToolWindows::dragTo(const std::string& id, float x, float y, bool drop)
{
    Rml::Element* left = document_->GetElementById("stripe-left");
    Rml::Element* right = document_->GetElementById("stripe-right");
    const float slack = 24.f * app_.window().dpRatio();
    bool found = false;
    Dock target = Dock::Left;
    const Rect l = rectOf(left), r = rectOf(right);
    if (x >= l.x0 - slack && x <= l.x1 + slack && y >= l.y0 && y <= l.y1) {
        // Above the middle of the gap between the left bar's groups is the left panel, below it the bottom one
        const Rect top = rectOf(group(Dock::Left)), bottom = rectOf(group(Dock::Bottom));
        target = y < (top.y1 + bottom.y0) / 2 ? Dock::Left : Dock::Bottom;
        found = true;
    } else if (x >= r.x0 - slack && x <= r.x1 + slack && y >= r.y0 && y <= r.y1) {
        target = Dock::Right;
        found = true;
    }
    for (Dock dock : allDocks)
        group(dock)->SetClass("cm-drop", !drop && found && dock == target);
    if (!drop || !found)
        return;
    // Its place among the buttons there: before the first whose middle is below the pointer
    int index = 0;
    for (Window* w : inDock(target)) {
        if (w->spec.id == id || !w->onBar || !w->available)
            continue;
        const Rect b = rectOf(w->button);
        if ((b.y0 + b.y1) / 2 < y)
            ++index;
    }
    // The index counted the other buttons only, so it's the new place in the same group too. After this event: moving a button while its own drag event runs isn't safe
    app_.post([this, id, target, index] { moveTo(id, target, index); });
}

void ToolWindows::changed()
{
    if (onChange)
        onChange();
}

nlohmann::json ToolWindows::save() const
{
    nlohmann::json windows = nlohmann::json::object();
    for (const auto& [id, w] : windows_)
        windows[id] = {{"dock", dockName(w->dock)}, {"order", w->order}, {"bar", w->onBar}};
    nlohmann::json docks = nlohmann::json::object();
    for (Dock dock : allDocks) {
        const Panel& panel = docks_[int(dock)];
        docks[dockName(dock)] = {{"active", panel.active}, {"visible", panel.visible}, {"size", panel.size}};
    }
    return {{"windows", windows}, {"docks", docks}};
}

void ToolWindows::load(const nlohmann::json& json)
{
    // Defaults first, then whatever was saved for windows that still exist
    int order = 0;
    std::vector<Window*> byAdded;
    for (auto& [id, w] : windows_)
        byAdded.push_back(w.get());
    std::sort(byAdded.begin(), byAdded.end(), [](const Window* a, const Window* b) { return a->order < b->order; });
    for (Window* w : byAdded) {
        w->dock = w->spec.dock;
        w->order = order++;
        w->onBar = true;
    }
    const float defaults[] = {280.f, 240.f, 320.f};
    for (Dock dock : allDocks) {
        docks_[int(dock)].active.clear();
        docks_[int(dock)].visible = false;
        docks_[int(dock)].size = defaults[int(dock)];
    }
    try {
        if (json.is_object() && json.contains("windows") && json["windows"].is_object())
            for (const auto& [id, saved] : json["windows"].items())
                if (Window* w = find(id); w && saved.is_object()) {
                    w->dock = dockFromName(saved.value("dock", std::string(dockName(w->dock))), w->dock);
                    w->order = saved.value("order", w->order);
                    w->onBar = saved.value("bar", true);
                }
        if (json.is_object() && json.contains("docks") && json["docks"].is_object())
            for (Dock dock : allDocks) {
                const nlohmann::json saved = json["docks"].value(dockName(dock), nlohmann::json::object());
                if (!saved.is_object())
                    continue;
                Panel& panel = docks_[int(dock)];
                const std::string active = saved.value("active", std::string());
                if (const Window* w = find(active); w && w->dock == dock)
                    panel.active = active;
                const Window* shown = find(panel.active);
                panel.visible = saved.value("visible", false) && shown && shown->spec.restore;
                panel.size = saved.value("size", panel.size);
            }
    } catch (const nlohmann::json::exception&) {
        // A damaged layout: the defaults stand
    }
    for (Dock dock : allDocks)
        renumber(dock);

    for (auto& [id, w] : windows_) {
        Rml::Element* body = docks_[int(w->dock)].body;
        if (w->content->GetParentNode() != body) {
            Rml::ElementPtr content = w->content->GetParentNode()->RemoveChild(w->content);
            body->AppendChild(std::move(content));
        }
        w->content->SetClass("cm-hidden", docks_[int(w->dock)].active != id);
    }
    for (Dock dock : allDocks) {
        setPanelVisible(dock, docks_[int(dock)].visible);
        setSize(dock, docks_[int(dock)].size);
        renderHeader(dock);
    }
    renderBars();
}

} // namespace cm
