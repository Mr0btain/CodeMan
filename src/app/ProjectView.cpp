#include "ProjectView.hpp"

#include "FileIcons.hpp"

#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/Overlay.hpp>
#include <tmui/Platform.hpp>
#include <tmui/components/Dialog.hpp>
#include <tmui/components/Menu.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cstdio>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;
using namespace Rml::Input;

namespace {

constexpr float rowHeight = 26.f; // dp, with the list's 2dp gap

/** A name for a new or renamed file: not empty, no folders in it, not . or .. */
std::string checkName(const std::string& name)
{
    if (name.empty())
        return "Give it a name";
    if (name.find_first_of("/\\") != std::string::npos)
        return "A name can't have / or \\ in it";
    if (name == "." || name == "..")
        return "That name is taken by the system";
    return {};
}

} // namespace

ProjectView::ProjectView(tmui::App& app, Rml::Element* panel) : app_(app), panel_(panel)
{
    title_ = panel->GetElementById("project-title"); // optional
    list_ = tmui::LazyColumn(panel->GetElementById("project-tree"));
    Rml::Element* list = list_.element();
    listen(list, Rml::EventId::Keydown, [this](Rml::Event& event) {
        if (onKey(event))
            event.StopPropagation();
    });
    listen(list, Rml::EventId::Mousedown, [this](Rml::Event& event) { onMouse(event); });
    listenDoubleClick(list, [this](Rml::Event& event) {
        // A file opens, a folder opens or closes; not on the arrow, whose own press already did. This runs before
        // onMouse (listenDoubleClick captures), so the pressed element is still there
        Rml::Element* target = event.GetTargetElement();
        const int index = rowAtEvent(event);
        if (tree_ && index >= 0 && !(target && target->IsClassSet("cm-tree-chevron"))) {
            event.StopPropagation();
            app_.post([this, index, alive = std::weak_ptr<char>(alive_)] {
                if (!alive.expired())
                    activate(index);
            });
        }
    });
}

void ProjectView::setRoot(const fs::path& root, Excludes excludes)
{
    excludes_ = excludes;
    tree_ = std::make_unique<FileTree>(root, std::move(excludes));
    selected_ = 0;
    selectedPath_ = tree_->root().path;
    if (title_)
        title_->SetInnerRML(escapeRml(tree_->root().name));
    update();
}

void ProjectView::clear()
{
    tree_.reset();
    selected_ = -1;
    selectedPath_.clear();
    list_.setRows(0, rowHeight, [](Rml::Element*, std::size_t) {});
}

void ProjectView::setExcludes(Excludes excludes)
{
    excludes_ = excludes;
    if (tree_) {
        tree_->setExcludes(std::move(excludes));
        update();
    }
}

void ProjectView::update()
{
    if (!tree_)
        return;
    const auto& rows = tree_->rows();
    // Keep the selection on the same file as rows come and go
    selected_ = -1;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i]->path == selectedPath_) {
            selected_ = int(i);
            break;
        }
    if (list_.count() == 0)
        list_.setRows(rows.size(), rowHeight, [this](Rml::Element* row, std::size_t i) { render(row, i); });
    else
        list_.setCount(rows.size());
    list_.refresh();
}

void ProjectView::render(Rml::Element* row, std::size_t index)
{
    if (!tree_ || index >= tree_->rows().size())
        return;
    const FileTree::Node& node = *tree_->rows()[index];
    std::string rml = "<div class=\"cm-tree-row\" style=\"padding-left: " + std::to_string(4 + node.depth * 16) + "dp\">";
    if (node.directory)
        rml += std::string("<svg class=\"cm-tree-chevron\" src=\"tm://icons/") +
               (node.expanded ? "chevron-down" : "chevron-right") + ".svg\"/>";
    else
        rml += "<span class=\"cm-tree-chevron\"/>";
    const FileIcon icon = fileIcon(node.path, node.directory);
    rml += "<svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src + "\"/>";
    const std::string extra = nameClass ? nameClass(node.path) : std::string();
    rml += "<span class=\"tm-body cm-tree-name" + (extra.empty() ? "" : " " + extra) + "\">" + escapeRml(node.name) + "</span>";
    rml += "</div>";
    row->SetInnerRML(rml);
    row->SetClass("cm-selected", int(index) == selected_);
}

void ProjectView::select(int index, bool scroll)
{
    if (!tree_)
        return;
    const auto& rows = tree_->rows();
    if (rows.empty())
        return;
    index = std::clamp(index, 0, int(rows.size()) - 1);
    selected_ = index;
    selectedPath_ = rows[std::size_t(index)]->path;
    if (scroll) {
        const auto [first, last] = list_.shownRows();
        // shownRows includes a margin of rows off screen; scroll only when the row is well out of view
        if (std::size_t(index) <= first || std::size_t(index) + 1 >= last)
            list_.scrollToIndex(std::size_t(std::max(0, index - 3)));
    }
    list_.refresh();
}

void ProjectView::restyle() { list_.refresh(); }

fs::path ProjectView::selected() const { return selectedPath_; }

void ProjectView::toggle(int index)
{
    FileTree::Node& node = *tree_->rows()[std::size_t(index)];
    if (!node.directory)
        return;
    tree_->setExpanded(node, !node.expanded);
    update();
}

void ProjectView::activate(int index)
{
    if (!tree_ || index < 0 || index >= int(tree_->rows().size()))
        return;
    FileTree::Node& node = *tree_->rows()[std::size_t(index)];
    if (node.directory)
        toggle(index);
    else if (onOpen)
        onOpen(node.path);
}

void ProjectView::focus()
{
    list_.element()->Focus(true);
}

void ProjectView::collapseAll()
{
    if (!tree_)
        return;
    std::vector<FileTree::Node*> open;
    for (FileTree::Node* node : tree_->rows())
        if (node->directory && node->expanded && node != &tree_->root())
            open.push_back(node);
    // Deepest first, so closing a parent doesn't hide a child still to close
    std::sort(open.begin(), open.end(), [](const FileTree::Node* a, const FileTree::Node* b) { return a->depth > b->depth; });
    for (FileTree::Node* node : open)
        tree_->setExpanded(*node, false);
    // The selection may have been inside a closed folder: keep it on a visible row
    const auto& rows = tree_->rows();
    selected_ = 0;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i]->path == selectedPath_)
            selected_ = int(i);
    selectedPath_ = rows.empty() ? std::filesystem::path() : rows[std::size_t(selected_)]->path;
    update();
}

bool ProjectView::reveal(const fs::path& path)
{
    if (!tree_)
        return false;
    FileTree::Node* node = tree_->reveal(path);
    if (!node)
        return false;
    selectedPath_ = node->path;
    update();
    select(selected_);
    return true;
}

void ProjectView::refresh(const std::set<fs::path>& folders)
{
    if (!tree_)
        return;
    for (const fs::path& folder : folders)
        tree_->refresh(folder);
    update();
}

int ProjectView::rowAtEvent(Rml::Event& event) const
{
    Rml::Element* list = list_.element();
    const float y = event.GetParameter<float>("mouse_y", 0.f) - list->GetAbsoluteOffset(Rml::BoxArea::Content).y +
                    list->GetScrollTop();
    const auto row = list_.rowAt(y);
    return row ? int(*row) : -1;
}

Rml::Element* ProjectView::rowElementAt(float y) const
{
    Rml::ElementList rows;
    list_.element()->QuerySelectorAll(rows, ".cm-tree-row");
    for (Rml::Element* row : rows) {
        const float top = row->GetAbsoluteOffset(Rml::BoxArea::Border).y;
        if (y >= top && y < top + row->GetBox().GetSize(Rml::BoxArea::Border).y)
            return row;
    }
    return nullptr;
}

void ProjectView::onMouse(Rml::Event& event)
{
    if (!tree_)
        return;
    const int index = rowAtEvent(event);
    const int button = event.GetParameter<int>("button", 0);
    focus();
    if (index < 0)
        return;
    // Read before select(), which draws the rows again and so deletes the element that was pressed
    Rml::Element* target = event.GetTargetElement();
    const bool chevron = target && target->IsClassSet("cm-tree-chevron") && tree_->rows()[std::size_t(index)]->directory;
    select(index, false);
    if (button == 0 && chevron)
        toggle(index);
    else if (button == 1) {
        Rml::Element* row = rowElementAt(event.GetParameter<float>("mouse_y", 0.f));
        contextMenu(index, row ? row : list_.element());
    }
}

bool ProjectView::onKey(Rml::Event& event)
{
    if (!tree_)
        return false;
    const int key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool modified = event.GetParameter<int>("ctrl_key", 0) || event.GetParameter<int>("alt_key", 0) ||
                          event.GetParameter<int>("meta_key", 0);
    if (modified)
        return false;
    const auto& rows = tree_->rows();
    const int count = int(rows.size());
    const int page = std::max(1, int(list_.element()->GetClientHeight() / (rowHeight * app_.window().dpRatio())) - 1);
    switch (key) {
    case KI_UP: select(selected_ - 1); return true;
    case KI_DOWN: select(selected_ + 1); return true;
    case KI_PRIOR: select(selected_ - page); return true;
    case KI_NEXT: select(selected_ + page); return true;
    case KI_HOME: select(0); return true;
    case KI_END: select(count - 1); return true;
    case KI_LEFT: {
        if (selected_ < 0)
            return true;
        FileTree::Node& node = *rows[std::size_t(selected_)];
        if (node.directory && node.expanded)
            toggle(selected_);
        else if (node.parent) {
            selectedPath_ = node.parent->path;
            update();
            select(selected_);
        }
        return true;
    }
    case KI_RIGHT: {
        if (selected_ < 0)
            return true;
        FileTree::Node& node = *rows[std::size_t(selected_)];
        if (node.directory && !node.expanded)
            toggle(selected_);
        else if (node.directory && !node.children.empty())
            select(selected_ + 1);
        return true;
    }
    case KI_RETURN:
    case KI_NUMPADENTER:
        activate(selected_);
        return true;
    case KI_DELETE:
        deleteSelected();
        return true;
    case KI_F2:
        renameSelected();
        return true;
    case KI_F6:
        if (shift) {
            renameSelected();
            return true;
        }
        return false;
    default:
        return false;
    }
}

fs::path ProjectView::targetFolder() const
{
    if (!tree_)
        return {};
    if (selected_ < 0)
        return tree_->root().path;
    const FileTree::Node& node = *tree_->rows()[std::size_t(selected_)];
    return node.directory ? node.path : node.path.parent_path();
}

void ProjectView::contextMenu(int index, Rml::Element* anchor)
{
    const FileTree::Node& node = *tree_->rows()[std::size_t(index)];
    const fs::path path = node.path;
    const bool isRoot = index == 0;
    std::vector<tmui::MenuItem> items;
    items.push_back({.text = "New File…", .onClick = [this] { newFile(); }, .icon = "file-text"});
    items.push_back({.text = "New Folder…", .onClick = [this] { newFolder(); }, .icon = "folder"});
    if (!node.directory)
        items.push_back({.text = "Open", .onClick = [this, path] { if (onOpen) onOpen(path); }, .trailingText = "Enter"});
    items.push_back({.text = "Rename…", .onClick = [this] { renameSelected(); }, .icon = "edit-2", .trailingText = "Shift+F6",
                     .enabled = !isRoot});
    items.push_back({.text = "Copy Path", .onClick = [path] { tmui::platform()->setClipboardText(path.string()); }, .icon = "copy"});
    items.push_back({.text = "Copy Relative Path",
                     .onClick = [this, path] {
                         tmui::platform()->setClipboardText(path.lexically_relative(tree_->root().path).generic_string());
                     }});
    items.push_back({.text = "Open in File Manager",
                     .onClick = [path, dir = node.directory] {
                         tmui::platform()->openPath((dir ? path : path.parent_path()).string());
                     },
                     .icon = "external-link"});
    items.push_back({.text = "Reload from Disk",
                     .onClick = [this, path, dir = node.directory] { refresh({dir ? path : path.parent_path()}); },
                     .icon = "refresh-cw"});
    items.push_back({.text = "Delete…", .onClick = [this] { deleteSelected(); }, .icon = "trash-2", .trailingText = "Delete",
                     .enabled = !isRoot, .destructive = true});
    tmui::openMenu(anchor, std::move(items), {.offsetX = 24.f, .offsetY = 0.f, .minWidth = 220.f});
}

void ProjectView::newFile() { create(false); }
void ProjectView::newFolder() { create(true); }

void ProjectView::create(bool folder)
{
    if (!tree_)
        return;
    const fs::path parent = targetFolder();
    tmui::editText(app_.context(),
                   {.label = folder ? "New Folder" : "New File",
                    .hint = "In " + parent.lexically_relative(tree_->root().path.parent_path()).generic_string(),
                    .placeholder = folder ? "name" : "name.cpp"},
                   [this, parent, folder](const std::string& name) {
                       if (!checkName(name).empty())
                           return false;
                       const fs::path path = parent / name;
                       std::error_code ec;
                       if (fs::exists(path, ec))
                           return false;
                       if (folder) {
                           fs::create_directory(path, ec);
                       } else {
                           std::FILE* file = std::fopen(path.string().c_str(), "wb");
                           if (!file)
                               ec = std::make_error_code(std::errc::permission_denied);
                           else
                               std::fclose(file);
                       }
                       if (ec) {
                           if (onMessage)
                               onMessage("Couldn't make " + name + ": " + ec.message());
                           return true;
                       }
                       tree_->refresh(parent);
                       reveal(path);
                       if (!folder && onOpen)
                           onOpen(path);
                       return true;
                   });
}

void ProjectView::renameSelected()
{
    if (!tree_ || selected_ <= 0)
        return;
    const fs::path path = selectedPath_;
    tmui::editText(app_.context(), {.label = "Rename", .value = path.filename().string(), .hint = "A new name"},
                   [this, path](const std::string& name) {
                       if (!checkName(name).empty())
                           return false;
                       const fs::path to = path.parent_path() / name;
                       if (to == path)
                           return true;
                       std::error_code ec;
                       if (fs::exists(to, ec))
                           return false;
                       fs::rename(path, to, ec);
                       if (ec) {
                           if (onMessage)
                               onMessage("Couldn't rename " + path.filename().string() + ": " + ec.message());
                           return true;
                       }
                       tree_->refresh(path.parent_path());
                       reveal(to);
                       if (onRenamed)
                           onRenamed(path, to);
                       return true;
                   });
}

void ProjectView::deleteSelected()
{
    if (!tree_ || selected_ <= 0)
        return;
    const FileTree::Node& node = *tree_->rows()[std::size_t(selected_)];
    const fs::path path = node.path;
    tmui::confirmDelete(app_.context(),
                        {.itemName = node.directory ? "folder " + node.name : node.name,
                         .note = node.directory ? "Everything in it is deleted too" : ""},
                        [this, path] {
                            std::error_code ec;
                            fs::remove_all(path, ec);
                            if (ec) {
                                if (onMessage)
                                    onMessage("Couldn't delete " + path.filename().string() + ": " + ec.message());
                                return;
                            }
                            if (onDeleted)
                                onDeleted(path);
                            selectedPath_ = path.parent_path();
                            tree_->refresh(path.parent_path());
                            update();
                        });
}

} // namespace cm
