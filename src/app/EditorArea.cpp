#include "EditorArea.hpp"

#include "ext/Packs.hpp"

#include "FileIcons.hpp"

#include "project/FileTree.hpp"

#include "core/TextFile.hpp"
#include "syntax/Syntax.hpp"
#include "ui/Listen.hpp"

#include <tmui/App.hpp>

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <set>
#include <cctype>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

std::string languageOf(const fs::path& path)
{
    // Packs first; the table below names files no pack covers yet, for the status bar
    if (const LanguageDef* def = packRegistry().forFile(path))
        return def->name;
    std::string extension = path.extension().string();
    for (char& c : extension)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    const std::string name = path.filename().string();
    static const char* const cpp[] = {".c", ".h", ".cc", ".cpp", ".cxx", ".c++", ".hpp", ".hh", ".hxx", ".h++",
                                      ".inl", ".ipp", ".tpp", ".ino", ".cu", ".cuh", ".m", ".mm"};
    for (const char* e : cpp)
        if (extension == e)
            return "C++";
    if (name == "CMakeLists.txt" || extension == ".cmake")
        return "CMake";
    struct Known {
        const char* extension;
        const char* language;
    };
    static const Known known[] = {
        {".java", "Java"},     {".kt", "Kotlin"},     {".kts", "Kotlin"},      {".py", "Python"},
        {".js", "JavaScript"}, {".mjs", "JavaScript"}, {".ts", "TypeScript"}, {".rs", "Rust"},
        {".go", "Go"},         {".cs", "C#"},         {".json", "JSON"},       {".jsonc", "JSON"},
        {".md", "Markdown"},   {".sh", "Shell"},      {".bash", "Shell"},      {".yml", "YAML"},
        {".yaml", "YAML"},     {".toml", "TOML"},     {".xml", "XML"},         {".html", "HTML"},
    };
    for (const Known& k : known)
        if (extension == k.extension)
            return k.language;
    return "Plain text";
}

LanguageConfig configFor(const fs::path& path, const std::string& language)
{
    if (const LanguageDef* def = packRegistry().forFile(path))
        return def->config;
    return languageConfigFor(language);
}

namespace {

fs::file_time_type modifiedTime(const fs::path& path)
{
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    return ec ? fs::file_time_type{} : time;
}

/** [path] is [root] or inside it */
bool isUnder(const fs::path& path, const fs::path& root)
{
    const fs::path relative = path.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

Rml::Element* addDiv(Rml::Element* parent, const char* classes, Rml::Element* before = nullptr)
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    if (before)
        return parent->InsertBefore(std::move(element), before);
    return parent->AppendChild(std::move(element));
}

} // namespace

EditorArea::EditorArea(tmui::App& app, Rml::Element* host) : app_(app), host_(host)
{
    addGroup();
}

EditorArea::Group& EditorArea::addGroup()
{
    auto group = std::make_unique<Group>();
    Group* g = group.get();
    if (!groups_.empty()) {
        splitter_ = addDiv(host_, "cm-group-splitter");
        listen(splitter_, Rml::EventId::Drag, [this](Rml::Event& event) {
            const float x = event.GetParameter<float>("mouse_x", 0.f) - host_->GetAbsoluteOffset(Rml::BoxArea::Content).x;
            const float width = host_->GetClientWidth();
            if (width > 0)
                setSplitRatio(x / width);
        });
    }
    g->root = addDiv(host_, "cm-group cm-island");
    g->strip = addDiv(g->root, "cm-tab-strip");
    g->stack = addDiv(g->root, "cm-editor-stack");
    g->find = std::make_unique<FindBar>(app_, g->root, g->stack);
    g->find->onMessage = [this](const std::string& text) { message(text); };
    g->empty = addDiv(g->stack, "cm-editor-empty");
    groups_.push_back(std::move(group));
    renderEmpty(*g);
    layoutGroups();
    return *g;
}

void EditorArea::removeGroup(int index)
{
    Group& group = *groups_[std::size_t(index)];
    host_->RemoveChild(group.root);
    groups_.erase(groups_.begin() + index);
    if (groups_.size() == 1 && splitter_) {
        host_->RemoveChild(splitter_);
        splitter_ = nullptr;
    }
    activeGroup_ = std::clamp(activeGroup_, 0, int(groups_.size()) - 1);
    layoutGroups();
}

void EditorArea::layoutGroups()
{
    if (groups_.size() == 1) {
        groups_[0]->root->SetProperty("flex", "1 1 0");
        return;
    }
    groups_[0]->root->SetProperty("flex", std::to_string(ratio_) + " 1 0");
    groups_[1]->root->SetProperty("flex", std::to_string(1.f - ratio_) + " 1 0");
}

void EditorArea::setSplitRatio(float ratio)
{
    ratio_ = std::clamp(ratio, 0.15f, 0.85f);
    layoutGroups();
}

void EditorArea::renderEmpty(Group& group)
{
    std::string rml;
    if (&group == groups_.front().get() || groups_.empty()) {
        rml += "<div class=\"cm-empty-title tm-title tm-muted\">No files open</div>";
        for (const auto& [what, keys] : emptyHints)
            rml += "<div class=\"cm-empty-hint\"><span class=\"tm-body tm-muted\">" + escapeRml(what) +
                   "</span><span class=\"tm-body cm-keys\">" + escapeRml(keys) + "</span></div>";
    }
    group.empty->SetInnerRML(rml);
    group.empty->SetClass("cm-hidden", !group.tabs.empty());
}

std::vector<EditorTab*> EditorArea::tabs(int group) const
{
    std::vector<EditorTab*> out;
    for (const auto& tab : groups_[std::size_t(group)]->tabs)
        out.push_back(tab.get());
    return out;
}

EditorTab* EditorArea::active() const
{
    const Group& group = *groups_[std::size_t(activeGroup_)];
    return group.active >= 0 ? group.tabs[std::size_t(group.active)].get() : nullptr;
}

EditorTab* EditorArea::find(const fs::path& path, int* group, int* index) const
{
    const fs::path target = path.lexically_normal();
    for (std::size_t g = 0; g < groups_.size(); ++g)
        for (std::size_t i = 0; i < groups_[g]->tabs.size(); ++i)
            if (groups_[g]->tabs[i]->path == target) {
                if (group)
                    *group = int(g);
                if (index)
                    *index = int(i);
                return groups_[g]->tabs[i].get();
            }
    return nullptr;
}

void EditorArea::locate(const EditorTab* tab, int& group, int& index) const
{
    group = index = -1;
    for (std::size_t g = 0; g < groups_.size(); ++g)
        for (std::size_t i = 0; i < groups_[g]->tabs.size(); ++i)
            if (groups_[g]->tabs[i].get() == tab) {
                group = int(g);
                index = int(i);
                return;
            }
}

EditorTab* EditorArea::open(const fs::path& rawPath, int groupIndex, bool focus)
{
    const fs::path path = fs::absolute(rawPath).lexically_normal();
    int foundGroup = 0, foundIndex = 0;
    if (EditorTab* existing = find(path, &foundGroup, &foundIndex)) {
        activate(foundGroup, foundIndex, focus);
        return existing;
    }

    TextFile file = readTextFile(path);
    if (!file.ok) {
        message(file.error);
        return nullptr;
    }
    if (file.binary) {
        message(path.filename().string() + " looks like a binary file, so it wasn't opened");
        return nullptr;
    }

    if (groupIndex == int(groups_.size()) && groups_.size() < 2)
        addGroup(); // a session restoring a split
    if (groupIndex < 0 || groupIndex >= int(groups_.size()))
        groupIndex = activeGroup_;
    Group& group = *groups_[std::size_t(groupIndex)];

    auto tab = std::make_unique<EditorTab>();
    EditorTab* t = tab.get();
    t->path = path;
    t->bom = file.bom;
    t->crlf = file.crlf;
    t->encoding = file.encoding;
    t->language = languageOf(path);
    t->modified = modifiedTime(path);
    t->largeFile = file.size > settings_.largeFileBytes;

    Rml::ElementPtr element = host_->GetOwnerDocument()->CreateElement("cm-editor");
    element->SetClassNames("tm-numeric cm-hidden");
    t->editor = rmlui_dynamic_cast<EditorElement*>(group.stack->AppendChild(std::move(element)));
    if (!t->editor) {
        message("The editor isn't registered");
        return nullptr;
    }
    t->editor->setLineEnding(file.crlf ? "\r\n" : "\n");
    t->editor->setLanguage(configFor(path, t->language));
    t->editor->setText(std::move(file.text));
    applyTo(*t);
    t->editor->setReadOnly(file.size > settings_.readOnlyBytes);
    t->savedState = t->editor->model().stateId();
    startSyntax(*t);
    if (t->largeFile)
        message(path.filename().string() + " is large: highlighting and soft wrap are off" +
                (t->editor->readOnly() ? ", and it's read-only" : ""));

    t->editor->onChange([this, t] {
        lastEdit_ = std::chrono::steady_clock::now();
        if (t->dirty() != t->shownDirty)
            renderTab(*t);
        int g = 0, i = 0;
        locate(t, g, i);
        if (g >= 0)
            groups_[std::size_t(g)]->find->refresh();
        stateChanged();
    });
    t->editor->onCaretMove([this] { stateChanged(); });
    t->editor->onTextChange([this, t](const TextChange& change) {
        if (onTextChange)
            onTextChange(*t, change);
    });
    t->editor->onModifierClick([this, t](std::size_t offset) { return onModifierClick && onModifierClick(*t, offset); });
    t->editor->onShortcut([this](Rml::Event& event) { return onShortcut && onShortcut(event); });
    listen(t->editor, Rml::EventId::Focus, [this, t](Rml::Event&) {
        int g = 0, i = 0;
        locate(t, g, i);
        if (g >= 0 && g != activeGroup_) {
            activeGroup_ = g;
            renderTabs();
            stateChanged();
        }
    });

    t->tab = addDiv(group.strip, "cm-tab");
    listen(t->tab, Rml::EventId::Mousedown, [this, t](Rml::Event& event) {
        int g = 0, i = 0;
        locate(t, g, i);
        if (g < 0)
            return;
        const int button = event.GetParameter<int>("button", 0);
        if (button == 2) {
            // Middle click closes, after this event is done with the tab
            app_.post([this, t] {
                int g2 = 0, i2 = 0;
                locate(t, g2, i2);
                if (g2 >= 0)
                    close(g2, i2);
            });
        } else if (button == 0) {
            Rml::Element* target = event.GetTargetElement();
            if (target && target->IsClassSet("cm-tab-close"))
                app_.post([this, t] {
                    int g2 = 0, i2 = 0;
                    locate(t, g2, i2);
                    if (g2 >= 0)
                        close(g2, i2);
                });
            else
                activate(g, i);
        }
    });

    // Dragged along the strip, the tab trades places with each neighbour whose middle the pointer passes
    listen(t->tab, Rml::EventId::Drag, [this, t](Rml::Event& event) {
        int g = 0, i = 0;
        locate(t, g, i);
        if (g < 0)
            return;
        const float x = event.GetParameter<float>("mouse_x", 0.f);
        const auto middle = [](Rml::Element* e) {
            return e->GetAbsoluteOffset(Rml::BoxArea::Border).x + e->GetBox().GetSize(Rml::BoxArea::Border).x / 2.f;
        };
        const auto& tabs = groups_[std::size_t(g)]->tabs;
        int to = i;
        while (to + 1 < int(tabs.size()) && x > middle(tabs[std::size_t(to + 1)]->tab))
            ++to;
        while (to > 0 && x < middle(tabs[std::size_t(to - 1)]->tab))
            --to;
        moveTab(g, i, to);
    });

    group.tabs.push_back(std::move(tab));
    renderTabs();
    if (onTabOpened)
        onTabOpened(*t);
    if (onOpened)
        onOpened(path);
    activate(groupIndex, int(group.tabs.size()) - 1, focus);
    return t;
}

void EditorArea::applyTo(EditorTab& tab)
{
    if (haveColors_)
        tab.editor->setColors(colors_);
    tab.editor->setTabSize(settings_.tabSize);
    tab.editor->setInsertSpaces(settings_.insertSpaces);
    bool wrap = settings_.softWrap;
    for (const std::string& pattern : settings_.softWrapFiles)
        wrap = wrap || globMatch(pattern, tab.path.filename().string());
    tab.editor->setSoftWrap(wrap && !tab.largeFile);
    tab.editor->setOccurrenceStyle(settings_.occurrences);
    tab.editor->setDisplay(settings_.display);
    tab.editor->setFont(settings_.fontFamily, settings_.fontSize, settings_.lineHeight);
    tab.editor->setAutoClose(settings_.autoClose);
}

void EditorArea::startSyntax(EditorTab& tab)
{
    tab.editor->setSyntax(nullptr);
    tab.editor->setFoldRegions({});
    const LanguageDef* def = packRegistry().forFile(tab.path);
    if (!def || !def->spec.language || tab.largeFile)
        return;
    if (auto syntax = Syntax::create(def->spec)) {
        EditorTab* t = &tab;
        EditorElement* editor = tab.editor;
        syntax->startBackground(editor->buffer(), [this](std::function<void()> task) { app_.post(std::move(task)); },
                                [this, t, editor] {
                                    editor->invalidateLines();
                                    if (const Syntax* s = editor->syntax())
                                        editor->setFoldRegions(s->folds());
                                    if (onSyntaxUpdated)
                                        onSyntaxUpdated(*t);
                                    app_.requestRedraw();
                                });
        editor->setSyntax(std::move(syntax));
    }
}

void EditorArea::attachFind(Group& group)
{
    group.find->attach(group.active >= 0 ? group.tabs[std::size_t(group.active)]->editor : nullptr);
}

FindBar& EditorArea::findBar() { return *groups_[std::size_t(activeGroup_)]->find; }

void EditorArea::renderTab(EditorTab& tab)
{
    // Two tabs with the same name: say which folder each is in
    std::string name = tab.path.filename().string();
    std::string where;
    for (const auto& group : groups_)
        for (const auto& other : group->tabs)
            if (other.get() != &tab && other->path.filename() == tab.path.filename())
                where = tab.path.parent_path().filename().string();
    tab.shownDirty = tab.dirty();
    std::string rml;
    const FileIcon icon = fileIcon(tab.path);
    rml += "<svg class=\"cm-tab-icon " + icon.tint + "\" src=\"" + icon.src + "\"/>";
    if (tab.shownDirty)
        rml += "<span class=\"cm-dirty-dot\"/>";
    const std::string extra = nameClass ? nameClass(tab.path) : std::string();
    rml += "<span class=\"tm-label cm-tab-name" + (extra.empty() ? "" : " " + extra) + "\">" + escapeRml(name) + "</span>";
    if (!where.empty())
        rml += "<span class=\"tm-caption tm-faint cm-tab-where\">" + escapeRml(where) + "</span>";
    rml += "<svg class=\"cm-tab-close\" src=\"tm://icons/x.svg\"/>";
    if (rml != tab.shownRml) {
        tab.shownRml = rml;
        tab.tab->SetInnerRML(rml);
    }
}

void EditorArea::moveTab(int groupIndex, int from, int to)
{
    if (groupIndex < 0 || groupIndex >= int(groups_.size()))
        return;
    Group& group = *groups_[std::size_t(groupIndex)];
    const int count = int(group.tabs.size());
    if (from < 0 || from >= count || to < 0 || to >= count || from == to)
        return;
    // One step at a time, moving the neighbour across the tab rather than the tab itself: the tab may be the one
    // being dragged, and taking it out of the strip would end the drag
    const auto tabAt = [&](int i) { return group.tabs[std::size_t(i)].get(); };
    const EditorTab* active = group.active >= 0 ? tabAt(group.active) : nullptr;
    for (int i = from; i != to;) {
        const int next = to > i ? i + 1 : i - 1;
        Rml::Element* moving = tabAt(i)->tab;
        Rml::Element* neighbour = tabAt(next)->tab;
        Rml::ElementPtr taken = group.strip->RemoveChild(neighbour);
        if (next > i)
            group.strip->InsertBefore(std::move(taken), moving);
        else if (Rml::Element* after = moving->GetNextSibling())
            group.strip->InsertBefore(std::move(taken), after);
        else
            group.strip->AppendChild(std::move(taken));
        std::swap(group.tabs[std::size_t(i)], group.tabs[std::size_t(next)]);
        i = next;
    }
    for (int i = 0; i < count; ++i)
        if (tabAt(i) == active)
            group.active = i;
    renderTabs();
    stateChanged();
}

void EditorArea::renderTabs()
{
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        Group& group = *groups_[g];
        for (std::size_t i = 0; i < group.tabs.size(); ++i) {
            EditorTab& tab = *group.tabs[i];
            renderTab(tab);
            tab.tab->SetClass("cm-active", int(i) == group.active);
            tab.tab->SetClass("cm-focused-group", int(i) == group.active && int(g) == activeGroup_);
        }
        renderEmpty(group);
    }
}

void EditorArea::activate(int groupIndex, int index, bool focus)
{
    Group& group = *groups_[std::size_t(groupIndex)];
    if (index < 0 || index >= int(group.tabs.size()))
        return;
    for (std::size_t i = 0; i < group.tabs.size(); ++i)
        group.tabs[i]->editor->SetClass("cm-hidden", int(i) != index);
    group.active = index;
    activeGroup_ = groupIndex;
    attachFind(group);
    renderTabs();
    if (focus)
        group.tabs[std::size_t(index)]->editor->focusEditor();
    stateChanged();
}

void EditorArea::focusActive()
{
    if (EditorTab* tab = active())
        tab->editor->focusEditor();
}

void EditorArea::tidyBeforeSave(EditorTab& tab)
{
    EditorElement* editor = tab.editor;
    if (editor->readOnly() || tab.largeFile || (!settings_.trimTrailingWhitespace && !settings_.finalNewline))
        return;
    const TextBuffer& b = editor->buffer();
    std::vector<TextEdit> edits;
    if (settings_.trimTrailingWhitespace) {
        // Not in Markdown, where two spaces at the end break the line, and not on the caret's line, so saving while
        // typing doesn't pull the caret back
        std::string ext = tab.path.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const bool markdown = ext == ".md" || ext == ".markdown";
        std::set<std::size_t> caretLines;
        for (const Selection& s : editor->model().selections())
            caretLines.insert(b.lineOf(s.caret));
        for (std::size_t line = 0; line < b.lineCount() && !markdown; ++line) {
            if (caretLines.count(line))
                continue;
            const std::string text = b.lineText(line);
            std::size_t end = text.size();
            if (end > 0 && text[end - 1] == '\r')
                --end;
            std::size_t keep = end;
            while (keep > 0 && (text[keep - 1] == ' ' || text[keep - 1] == '\t'))
                --keep;
            if (keep < end)
                edits.push_back({b.lineStart(line) + keep, b.lineStart(line) + end, ""});
        }
    }
    if (settings_.finalNewline && b.length() > 0 && b.at(b.length() - 1) != '\n')
        edits.push_back({b.length(), b.length(), editor->model().newline});
    if (!edits.empty())
        editor->model().apply(std::move(edits));
}

bool EditorArea::save(EditorTab& tab)
{
    if (!tab.dirty())
        return true;
    tidyBeforeSave(tab);
    std::string error;
    if (!writeTextFile(tab.path, tab.editor->buffer().text(), tab.bom, tab.encoding, &error)) {
        message("Couldn't save " + tab.path.filename().string() + ": " + error);
        return false;
    }
    tab.savedState = tab.editor->model().stateId();
    tab.editor->model().breakUndoGroup();
    tab.modified = modifiedTime(tab.path);
    renderTab(tab);
    stateChanged();
    if (onSaved)
        onSaved(tab.path);
    return true;
}

int EditorArea::saveAll()
{
    int saved = 0;
    for (auto& group : groups_)
        for (auto& tab : group->tabs)
            if (tab->dirty() && save(*tab))
                ++saved;
    return saved;
}

bool EditorArea::anyDirty() const
{
    for (const auto& group : groups_)
        for (const auto& tab : group->tabs)
            if (tab->dirty())
                return true;
    return false;
}

void EditorArea::close(int groupIndex, int index)
{
    Group& group = *groups_[std::size_t(groupIndex)];
    if (index < 0 || index >= int(group.tabs.size()))
        return;
    EditorTab& tab = *group.tabs[std::size_t(index)];
    save(tab);
    if (onTabClosing)
        onTabClosing(tab);
    if (index == group.active)
        group.find->attach(nullptr);
    group.strip->RemoveChild(tab.tab);
    group.stack->RemoveChild(tab.editor);
    group.tabs.erase(group.tabs.begin() + index);

    if (group.tabs.empty() && groups_.size() > 1) {
        removeGroup(groupIndex);
        renderTabs();
        activate(activeGroup_, groups_[std::size_t(activeGroup_)]->active);
        stateChanged();
        return;
    }
    // IntelliJ goes to the tab on the left
    group.active = group.tabs.empty() ? -1 : std::max(0, std::min(index, int(group.tabs.size())) - (index > 0 ? 1 : 0));
    if (group.active >= 0) {
        activate(groupIndex, group.active);
    } else {
        group.find->close(false);
        renderTabs();
    }
    stateChanged();
}

void EditorArea::closeActive()
{
    if (groups_[std::size_t(activeGroup_)]->active >= 0)
        close(activeGroup_, groups_[std::size_t(activeGroup_)]->active);
}

void EditorArea::closeAll()
{
    while (groups_.size() > 1 || !groups_[0]->tabs.empty()) {
        const int g = int(groups_.size()) - 1;
        close(g, int(groups_[std::size_t(g)]->tabs.size()) - 1);
    }
}

void EditorArea::cycle(int direction)
{
    Group& group = *groups_[std::size_t(activeGroup_)];
    const int count = int(group.tabs.size());
    if (count > 1)
        activate(activeGroup_, ((group.active + direction) % count + count) % count);
}

void EditorArea::splitRight()
{
    EditorTab* tab = active();
    if (!tab)
        return;
    if (groups_.size() == 1) {
        // A file is open in one tab at a time for now, so a split needs a second file to move over
        if (groups_[0]->tabs.size() < 2) {
            message("Open a second file to split: each file is in one tab for now");
            return;
        }
        addGroup();
    }
    const int from = activeGroup_;
    const int to = from == 0 ? 1 : 0;
    Group& source = *groups_[std::size_t(from)];
    Group& target = *groups_[std::size_t(to)];

    // Move the tab and its editor (with its text, undo and colors) to the other group
    const int index = source.active;
    source.find->attach(nullptr);
    std::unique_ptr<EditorTab> moving = std::move(source.tabs[std::size_t(index)]);
    source.tabs.erase(source.tabs.begin() + index);
    Rml::ElementPtr editor = source.stack->RemoveChild(moving->editor);
    Rml::ElementPtr strip = source.strip->RemoveChild(moving->tab);
    target.stack->AppendChild(std::move(editor));
    target.strip->AppendChild(std::move(strip));
    target.tabs.push_back(std::move(moving));
    source.active = source.tabs.empty() ? -1 : std::max(0, index - 1);
    if (source.active >= 0)
        for (std::size_t i = 0; i < source.tabs.size(); ++i)
            source.tabs[i]->editor->SetClass("cm-hidden", int(i) != source.active);
    attachFind(source);

    if (source.tabs.empty() && groups_.size() > 1) {
        removeGroup(from);
        activate(0, int(groups_[0]->tabs.size()) - 1);
    } else {
        activate(to, int(target.tabs.size()) - 1);
    }
}

void EditorArea::unsplit()
{
    if (groups_.size() < 2)
        return;
    EditorTab* keep = active();
    Group& source = *groups_[1];
    Group& target = *groups_[0];
    source.find->attach(nullptr);
    target.find->attach(nullptr);
    for (auto& tab : source.tabs) {
        target.stack->AppendChild(source.stack->RemoveChild(tab->editor));
        target.strip->AppendChild(source.strip->RemoveChild(tab->tab));
        target.tabs.push_back(std::move(tab));
    }
    source.tabs.clear();
    removeGroup(1);
    int g = 0, i = 0;
    locate(keep, g, i);
    if (i >= 0)
        activate(0, i);
    else
        renderTabs();
}

void EditorArea::checkDisk(const fs::path& path)
{
    EditorTab* tab = find(path);
    if (!tab)
        return;
    const auto modified = modifiedTime(tab->path);
    if (modified == tab->modified || modified == fs::file_time_type{})
        return;
    tab->modified = modified;
    if (tab->dirty()) {
        if (onConflict)
            onConflict(*tab);
        else
            message(tab->path.filename().string() + " changed on disk; your changes here are kept");
        return;
    }
    reload(*tab);
}

bool EditorArea::reload(EditorTab& tab, std::optional<Encoding> encoding)
{
    TextFile file = readTextFile(tab.path, std::size_t(-1) >> 1, encoding);
    if (!file.ok || file.binary) {
        message(file.ok ? tab.path.filename().string() + " is binary now" : file.error);
        return false;
    }
    EditorElement* editor = tab.editor;
    tab.modified = modifiedTime(tab.path);
    tab.bom = file.bom;
    tab.crlf = file.crlf;
    editor->setLineEnding(file.crlf ? "\r\n" : "\n");
    const bool reinterpret = encoding && *encoding != tab.encoding;
    tab.encoding = file.encoding;
    if (file.text != editor->buffer().text()) {
        const std::size_t caret = std::min(editor->caret(), file.text.size());
        const float scroll = editor->scrollY();
        if (!reinterpret && file.text.size() < (8u << 20)) {
            // As an edit, so undo can bring back what was there
            EditModel& model = editor->model();
            const bool wasReadOnly = model.readOnly;
            model.readOnly = false;
            model.breakUndoGroup();
            model.apply({{0, editor->buffer().length(), file.text}}, {Selection::at(caret)});
            model.breakUndoGroup();
            model.readOnly = wasReadOnly;
        } else {
            editor->setText(std::move(file.text));
            startSyntax(tab);
            editor->setCaret(caret);
            if (onTextReset)
                onTextReset(tab);
        }
        editor->scrollTo(scroll);
    }
    tab.savedState = editor->model().stateId();
    renderTab(tab);
    stateChanged();
    return true;
}

bool EditorArea::convertEncoding(EditorTab& tab, Encoding encoding)
{
    const Encoding was = tab.encoding;
    const bool wasBom = tab.bom;
    tab.encoding = encoding;
    // UTF-16 always gets its byte order mark; UTF-8 keeps whatever it had
    tab.bom = encoding == Encoding::Utf16LE || encoding == Encoding::Utf16BE || (encoding == Encoding::Utf8 && wasBom);
    std::string error;
    if (!writeTextFile(tab.path, tab.editor->buffer().text(), tab.bom, tab.encoding, &error)) {
        tab.encoding = was;
        tab.bom = wasBom;
        message("Couldn't convert to " + encodingName(encoding) + ": " + error);
        return false;
    }
    tab.savedState = tab.editor->model().stateId();
    tab.modified = modifiedTime(tab.path);
    renderTab(tab);
    stateChanged();
    message("Saved " + tab.path.filename().string() + " as " + encodingName(encoding));
    return true;
}

void EditorArea::setLineEnding(EditorTab& tab, bool crlf)
{
    const std::string text = tab.editor->buffer().text();
    std::string converted;
    converted.reserve(text.size() + text.size() / 16);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
            continue;
        if (text[i] == '\n' && crlf)
            converted += '\r';
        converted += text[i];
    }
    tab.crlf = crlf;
    tab.editor->setLineEnding(crlf ? "\r\n" : "\n");
    if (converted != text) {
        const std::size_t line = tab.editor->caretLine();
        tab.editor->run([&](EditModel& m) { m.apply({{0, text.size(), converted}}, {Selection::at(0)}); });
        tab.editor->setCaret(tab.editor->buffer().lineStart(line));
    }
    stateChanged();
}

void EditorArea::setSoftWrap(EditorTab& tab, bool wrap)
{
    tab.editor->setSoftWrap(wrap && !tab.largeFile);
    stateChanged();
}

void EditorArea::setReadOnly(EditorTab& tab, bool readOnly)
{
    tab.editor->setReadOnly(readOnly);
    stateChanged();
}

void EditorArea::renamed(const fs::path& from, const fs::path& to)
{
    const fs::path a = from.lexically_normal(), b = to.lexically_normal();
    for (auto& group : groups_)
        for (auto& tab : group->tabs)
            if (isUnder(tab->path, a)) {
                const fs::path old = tab->path;
                tab->path = (b / tab->path.lexically_relative(a)).lexically_normal();
                const std::string before = tab->language;
                tab->language = languageOf(tab->path);
                if (tab->language != before) {
                    tab->editor->setLanguage(configFor(tab->path, tab->language));
                    startSyntax(*tab);
                }
                if (onTabRenamed)
                    onTabRenamed(*tab, old);
            }
    renderTabs();
    stateChanged();
}

void EditorArea::deleted(const fs::path& path)
{
    const fs::path target = path.lexically_normal();
    for (int g = int(groups_.size()) - 1; g >= 0; --g)
        for (int i = int(groups_[std::size_t(g)]->tabs.size()) - 1; i >= 0; --i) {
            EditorTab& tab = *groups_[std::size_t(g)]->tabs[std::size_t(i)];
            if (isUnder(tab.path, target)) {
                tab.savedState = tab.editor->model().stateId(); // nothing to save: it's gone
                close(g, i);
            }
        }
}

void EditorArea::setColors(const tmui::Colors& colors)
{
    colors_ = colors;
    haveColors_ = true;
    for (auto& group : groups_)
        for (auto& tab : group->tabs)
            tab->editor->setColors(colors);
}

void EditorArea::setSettings(EditorSettings settings)
{
    settings_ = settings;
    for (auto& group : groups_)
        for (auto& tab : group->tabs)
            applyTo(*tab);
}

void EditorArea::stateChanged()
{
    if (onStateChange)
        onStateChange();
}

void EditorArea::message(const std::string& text)
{
    if (onMessage)
        onMessage(text);
}

} // namespace cm
