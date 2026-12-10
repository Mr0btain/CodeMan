#include "HierarchyView.hpp"

#include "EditorArea.hpp"
#include "LanguageServers.hpp"
#include "lsp/Positions.hpp"
#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Input.h>
#include <tmui/App.hpp>

#include <algorithm>
#include <cstring>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace Rml::Input;

namespace {

/** A tree this big has stopped helping: past it, nodes don't open */
constexpr std::size_t maxNodes = 5000;

const char* toneOf(const char* letter)
{
    if (!std::strcmp(letter, "C") || !std::strcmp(letter, "S") || !std::strcmp(letter, "T"))
        return "cm-kind-accent";
    if (!std::strcmp(letter, "E") || !std::strcmp(letter, "v"))
        return "cm-kind-success";
    if (!std::strcmp(letter, "f"))
        return "cm-kind-warning";
    return "cm-kind-neutral";
}

const char* noun(HierarchyView::Mode mode)
{
    switch (mode) {
    case HierarchyView::Mode::Callers: return "callers";
    case HierarchyView::Mode::Callees: return "callees";
    case HierarchyView::Mode::Subtypes: return "subtypes";
    case HierarchyView::Mode::Supertypes: return "supertypes";
    }
    return "";
}

} // namespace

const std::vector<std::string>& HierarchyView::modeNames()
{
    static const std::vector<std::string> names = {"Callers", "Callees", "Subtypes", "Supertypes"};
    return names;
}

HierarchyView::HierarchyView(tmui::App& app, Rml::Element* list, EditorArea& editors, LanguageServers& servers)
    : app_(app), list_(list), editors_(editors), servers_(servers)
{
    status_ = "Put the caret on a function and press Ctrl+Alt+H for its callers, or on a class and press Ctrl+H for "
              "its subtypes";
    render();
    const std::weak_ptr<char> alive = alive_;
    listen(list_, Rml::EventId::Mousedown, [this, alive](Rml::Event& event) {
        if (alive.expired() || event.GetParameter<int>("button", 0) != 0)
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                const int row = index->Get<int>();
                // Read before select(), which draws the rows again and so deletes the element that was pressed
                Rml::Element* target = event.GetTargetElement();
                const bool chevron = target && target->IsClassSet("cm-tree-chevron");
                select(row);
                if (chevron)
                    toggle(row);
                return;
            }
    });
    listenDoubleClick(list_, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-row")) {
                const int row = index->Get<int>();
                event.StopPropagation();
                app_.post([this, alive, row] {
                    if (!alive.expired())
                        activate(row);
                });
                return;
            }
    });
    listen(list_, Rml::EventId::Keydown, [this, alive](Rml::Event& event) {
        if (!alive.expired() && onKey(event))
            event.StopPropagation();
    });
}

HierarchyView::~HierarchyView() { alive_.reset(); }

std::string HierarchyView::modeName() const { return modeNames()[std::size_t(mode_)]; }

std::function<void()> HierarchyView::track()
{
    ++pending_;
    return [this, alive = std::weak_ptr<char>(alive_)] {
        if (!alive.expired())
            --pending_;
    };
}

void HierarchyView::focus() { list_->Focus(); }

void HierarchyView::showCalls()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    LspClient* client = servers_.clientFor(*tab);
    if (!client || !client->supports("callHierarchyProvider")) {
        if (onMessage)
            onMessage("No language server shows call hierarchies in " + tab->language + " files");
        return;
    }
    const bool utf8 = client->utf8();
    prepare(lastCalls_, servers_.serverIdFor(*tab), LanguageServers::uriOf(*tab),
            toLspPosition(tab->editor->buffer(), tab->editor->caret(), utf8), utf8);
}

void HierarchyView::showTypes()
{
    EditorTab* tab = editors_.active();
    if (!tab)
        return;
    LspClient* client = servers_.clientFor(*tab);
    if (!client || !client->supports("typeHierarchyProvider")) {
        if (onMessage)
            onMessage("No language server shows type hierarchies in " + tab->language + " files");
        return;
    }
    const bool utf8 = client->utf8();
    prepare(lastTypes_, servers_.serverIdFor(*tab), LanguageServers::uriOf(*tab),
            toLspPosition(tab->editor->buffer(), tab->editor->caret(), utf8), utf8);
}

void HierarchyView::setMode(const std::string& name)
{
    const auto it = std::find(modeNames().begin(), modeNames().end(), name);
    if (it == modeNames().end())
        return;
    const Mode mode = Mode(it - modeNames().begin());
    if (mode == mode_)
        return;
    if (nodes_.empty()) {
        mode_ = mode;
        (calls(mode) ? lastCalls_ : lastTypes_) = mode;
        render();
        return;
    }
    const HierarchyItem root = nodes_[0].item;
    if (calls(mode) == calls(mode_)) {
        mode_ = mode;
        (calls(mode) ? lastCalls_ : lastTypes_) = mode;
        setRoot(root);
    } else {
        // The other kind of hierarchy: the server finds the item again, at the same place
        prepare(mode, serverId_, root.uri, root.selectionRange.start, utf8_);
    }
}

void HierarchyView::prepare(Mode mode, const std::string& serverId, const std::string& uri, LspPosition position,
                            bool utf8)
{
    mode_ = mode;
    (calls(mode) ? lastCalls_ : lastTypes_) = mode;
    serverId_ = serverId;
    utf8_ = utf8;
    const int generation = ++generation_;
    nodes_.clear();
    selected_ = -1;
    LspClient* client = servers_.clientById(serverId);
    const char* capability = calls(mode) ? "callHierarchyProvider" : "typeHierarchyProvider";
    if (!client || !client->supports(capability)) {
        status_ = std::string("The language server isn't running, or doesn't show ") +
                  (calls(mode) ? "call" : "type") + " hierarchies";
        render();
        return;
    }
    status_ = calls(mode) ? "Looking for the function..." : "Looking for the type...";
    render();
    const std::weak_ptr<char> alive = alive_;
    auto done = track();
    auto finish = [this, alive, generation, done](std::function<void()> work) {
        app_.post([this, alive, generation, done, work = std::move(work)] {
            done();
            if (!alive.expired() && generation == generation_)
                work();
        });
    };
    client->request(
        calls(mode) ? "textDocument/prepareCallHierarchy" : "textDocument/prepareTypeHierarchy",
        {{"textDocument", {{"uri", uri}}}, {"position", {{"line", position.line}, {"character", position.character}}}},
        [this, finish, mode](const Json& result) {
            std::vector<HierarchyItem> items = parseHierarchyItems(result);
            finish([this, mode, items = std::move(items)] {
                if (items.empty()) {
                    status_ = calls(mode) ? "Put the caret on the name of a function or method"
                                          : "Put the caret on the name of a class, struct or union";
                    render();
                    return;
                }
                setRoot(items.front());
            });
        },
        [this, finish](const Json& error) {
            const std::string why = error.is_object() ? error.value("message", std::string()) : std::string();
            finish([this, why] {
                status_ = "The language server couldn't say" + (why.empty() ? std::string() : ": " + why);
                render();
            });
        });
}

void HierarchyView::setRoot(HierarchyItem item)
{
    ++generation_;
    nodes_.clear();
    Node root;
    root.item = std::move(item);
    nodes_.push_back(std::move(root));
    selected_ = 0;
    load(0);
}

void HierarchyView::load(int index)
{
    Node& node = nodes_[std::size_t(index)];
    if (node.loaded || node.loading || node.recursive)
        return;
    if (nodes_.size() >= maxNodes) {
        if (onMessage)
            onMessage("The hierarchy is too big to open further");
        return;
    }
    LspClient* client = servers_.clientById(serverId_);
    if (!client) {
        if (onMessage)
            onMessage("The language server isn't running");
        return;
    }
    node.loading = true;
    render();
    const char* method = mode_ == Mode::Callers    ? "callHierarchy/incomingCalls"
                         : mode_ == Mode::Callees  ? "callHierarchy/outgoingCalls"
                         : mode_ == Mode::Subtypes ? "typeHierarchy/subtypes"
                                                   : "typeHierarchy/supertypes";
    const Mode mode = mode_;
    const int generation = generation_;
    const std::weak_ptr<char> alive = alive_;
    auto done = track();
    auto finish = [this, alive, generation, index, done](std::vector<HierarchyCall> children, std::string error) {
        app_.post([this, alive, generation, index, done, children = std::move(children), error = std::move(error)] {
            done();
            if (alive.expired() || generation != generation_ || std::size_t(index) >= nodes_.size())
                return;
            nodes_[std::size_t(index)].loading = false;
            nodes_[std::size_t(index)].loaded = true;
            nodes_[std::size_t(index)].expanded = true;
            if (!error.empty() && onMessage)
                onMessage("The language server couldn't say: " + error);
            for (const HierarchyCall& child : children) {
                Node n;
                n.item = child.item;
                n.ranges = child.ranges;
                n.parent = index;
                n.depth = nodes_[std::size_t(index)].depth + 1;
                // Back to a node above it: it would open forever
                for (int up = index; up >= 0; up = nodes_[std::size_t(up)].parent)
                    if (nodes_[std::size_t(up)].item.same(n.item)) {
                        n.recursive = true;
                        break;
                    }
                nodes_.push_back(std::move(n));
                nodes_[std::size_t(index)].children.push_back(int(nodes_.size()) - 1);
            }
            render();
        });
    };
    client->request(
        method, {{"item", node.item.raw}},
        [finish, mode](const Json& result) {
            if (calls(mode)) {
                finish(parseHierarchyCalls(result, mode == Mode::Callers), {});
            } else {
                std::vector<HierarchyCall> types;
                for (HierarchyItem& item : parseHierarchyItems(result))
                    types.push_back({std::move(item), {}});
                finish(std::move(types), {});
            }
        },
        [finish](const Json& error) {
            std::string why = error.is_object() ? error.value("message", std::string()) : std::string();
            finish({}, why.empty() ? std::string("no answer") : why);
        });
}

std::vector<int> HierarchyView::visible() const
{
    std::vector<int> out;
    if (nodes_.empty())
        return out;
    // Depth first, from the root, through open nodes
    std::vector<int> stack = {0};
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        out.push_back(i);
        const Node& n = nodes_[std::size_t(i)];
        if (n.expanded)
            for (auto it = n.children.rbegin(); it != n.children.rend(); ++it)
                stack.push_back(*it);
    }
    return out;
}

std::vector<HierarchyView::Row> HierarchyView::rows() const
{
    std::vector<Row> out;
    for (int i : visible()) {
        const Node& n = nodes_[std::size_t(i)];
        out.push_back({n.item.name, n.depth, n.expanded, n.recursive});
    }
    return out;
}

void HierarchyView::render()
{
    if (nodes_.empty()) {
        list_->SetInnerRML("<div class=\"cm-open-files-empty tm-body tm-muted\">" + escapeRml(status_) + "</div>");
        return;
    }
    const std::vector<int> shown = visible();
    selected_ = std::clamp(selected_, 0, int(shown.size()) - 1);
    std::string rml;
    for (std::size_t row = 0; row < shown.size(); ++row) {
        const Node& n = nodes_[std::size_t(shown[row])];
        rml += "<div class=\"cm-structure-item" + std::string(int(row) == selected_ ? " cm-selected" : "") +
               "\" data-row=\"" + std::to_string(row) + "\" style=\"padding-left: " + std::to_string(4 + 16 * n.depth) +
               "dp\">";
        const bool leaf = n.recursive || (n.loaded && n.children.empty());
        if (leaf)
            rml += "<span class=\"cm-tree-chevron\"/>";
        else
            rml += std::string("<svg class=\"cm-tree-chevron\" src=\"tm://icons/") +
                   (n.expanded ? "chevron-down" : "chevron-right") + ".svg\"/>";
        const char* letter = symbolKindLetter(n.item.kind);
        rml += "<span class=\"cm-kind " + std::string(toneOf(letter)) + " tm-caption\">" + letter + "</span>";
        rml += "<span class=\"tm-body\">" + escapeRml(n.item.name) + "</span>";
        // Where it is: the file and line, as IntelliJ shows it
        const std::string path = LspClient::uriPath(n.item.uri);
        std::string where = path.empty() ? n.item.uri : fs::path(path).filename().string();
        where += ":" + std::to_string(n.item.selectionRange.start.line + 1);
        if (n.ranges.size() > 1)
            where += "  (" + std::to_string(n.ranges.size()) + " calls)";
        rml += "<span class=\"tm-caption tm-faint\">" + escapeRml(where) + "</span>";
        if (n.recursive)
            rml += "<span class=\"tm-caption tm-muted\">recursive</span>";
        if (n.loading)
            rml += "<span class=\"tm-caption tm-muted\">...</span>";
        rml += "</div>";
        // The root with nothing under it
        if (shown[row] == 0 && n.loaded && n.children.empty())
            rml += "<div class=\"cm-open-files-empty tm-body tm-muted\">No " + std::string(noun(mode_)) + "</div>";
    }
    list_->SetInnerRML(rml);
}

void HierarchyView::select(int row)
{
    const std::vector<int> shown = visible();
    if (shown.empty())
        return;
    row = std::clamp(row, 0, int(shown.size()) - 1);
    if (row == selected_)
        return;
    selected_ = row;
    render();
    for (int i = 0; i < list_->GetNumChildren(); ++i) {
        Rml::Element* child = list_->GetChild(i);
        if (const Rml::Variant* index = child->GetAttribute("data-row"); index && index->Get<int>() == row) {
            child->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
            break;
        }
    }
}

void HierarchyView::toggle(int row)
{
    const std::vector<int> shown = visible();
    if (row < 0 || row >= int(shown.size()))
        return;
    Node& n = nodes_[std::size_t(shown[std::size_t(row)])];
    if (n.recursive || n.loading)
        return;
    if (!n.loaded) {
        load(shown[std::size_t(row)]);
        return;
    }
    n.expanded = !n.expanded;
    render();
}

void HierarchyView::activate(int row)
{
    const std::vector<int> shown = visible();
    if (row < 0 || row >= int(shown.size()) || !onOpen)
        return;
    const Node& n = nodes_[std::size_t(shown[std::size_t(row)])];
    const std::string path = LspClient::uriPath(n.item.uri);
    if (path.empty())
        return;
    // A caller: where it calls. Anything else: the symbol itself
    const LspPosition at = mode_ == Mode::Callers && !n.ranges.empty() ? n.ranges.front().start : n.item.selectionRange.start;
    onOpen(fs::path(path), at, utf8_);
}

bool HierarchyView::onKey(Rml::Event& event)
{
    if (event.GetParameter<int>("ctrl_key", 0) || event.GetParameter<int>("alt_key", 0) ||
        event.GetParameter<int>("meta_key", 0))
        return false;
    const std::vector<int> shown = visible();
    if (shown.empty())
        return false;
    switch (event.GetParameter<int>("key_identifier", KI_UNKNOWN)) {
    case KI_UP: select(selected_ - 1); return true;
    case KI_DOWN: select(selected_ + 1); return true;
    case KI_HOME: select(0); return true;
    case KI_END: select(int(shown.size()) - 1); return true;
    case KI_RIGHT: {
        const Node& n = nodes_[std::size_t(shown[std::size_t(selected_)])];
        if (n.expanded && !n.children.empty())
            select(selected_ + 1);
        else if (!n.expanded)
            toggle(selected_);
        return true;
    }
    case KI_LEFT: {
        const Node& n = nodes_[std::size_t(shown[std::size_t(selected_)])];
        if (n.expanded) {
            toggle(selected_);
        } else if (n.parent >= 0) {
            const auto it = std::find(shown.begin(), shown.end(), n.parent);
            if (it != shown.end())
                select(int(it - shown.begin()));
        }
        return true;
    }
    case KI_RETURN:
    case KI_NUMPADENTER:
        activate(selected_);
        return true;
    default:
        return false;
    }
}

} // namespace cm
