#include "Workbench.hpp"

#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/Platform.hpp>
#include <tmui/Theme.hpp>
#include <tmui/Window.hpp>
#include <tmui/components/Button.hpp>
#include <tmui/components/Containers.hpp>
#include <tmui/components/Dialog.hpp>
#include <tmui/components/Menu.hpp>
#include <tmui/components/Selection.hpp>
#include <tmui/components/Snackbar.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <SDL3/SDL.h>

#include "core/TextFile.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** Commands in each menu, in order; "-" starts a new group (shown as a gap for now) */
const std::vector<std::pair<std::string, std::vector<std::string>>> menus = {
    {"file", {"file.openFolder", "file.openRecent", "file.newFile", "file.newFolder", "file.save", "file.saveAll",
              "file.reload", "file.toggleReadOnly", "editor.close", "file.closeProject", "app.settings",
              "app.openSettingsFile", "app.quit"}},
    {"edit", {"edit.undo", "edit.redo", "edit.cut", "edit.copy", "edit.paste", "edit.selectAll", "find.find",
              "find.replace", "find.next", "find.previous", "find.inFiles", "find.replaceInFiles", "edit.duplicate",
              "edit.deleteLine", "edit.joinLines", "edit.toggleCase"}},
    {"selection", {"edit.extendSelection", "edit.shrinkSelection", "edit.selectNextOccurrence",
                   "edit.unselectOccurrence", "edit.selectAllOccurrences", "edit.addCaretAbove", "edit.addCaretBelow",
                   "edit.moveLineUp", "edit.moveLineDown"}},
    {"view", {"view.toggleProject", "view.toggleFind", "view.softWrap", "view.splitRight", "view.unsplit",
              "view.toggleDark"}},
    {"navigate", {"navigate.searchEverywhere", "navigate.gotoFile", "navigate.gotoLine", "navigate.findAction",
                  "navigate.recentFiles", "edit.matchingBracket", "editor.nextTab", "editor.previousTab",
                  "project.reveal"}},
    {"code", {"edit.commentLine", "edit.commentBlock", "edit.newLineAbove", "file.lineEndingLF", "file.lineEndingCRLF"}},
    {"help", {"app.showDefaultSettings", "help.about"}},
};

Rml::Element* addDiv(Rml::Element* parent, const char* classes)
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    return parent->AppendChild(std::move(element));
}

void setText(Rml::Element* element, const std::string& text)
{
    if (element)
        element->SetInnerRML(escapeRml(text));
}

} // namespace

Workbench::Workbench(tmui::App& app, Rml::ElementDocument* document, fs::path dataDir)
    : app_(app), document_(document), dataDir_(std::move(dataDir)), recent_(dataDir_ / "recent-projects.json"), quick_(app)
{
    timers_ = std::make_unique<Timers>(app_);
    editors_ = std::make_unique<EditorArea>(app_, document_->GetElementById("editors"));
    findInFiles_ = std::make_unique<FindInFilesView>(app_, *timers_, document_->GetElementById("find-window-content"));
    findInFiles_->baseOptions = [this] { return findOptions(); };
    findInFiles_->onOpenMatch = [this](const fs::path& path, std::size_t offset, std::size_t length) { openAt(path, offset, length); };
    findInFiles_->onReplaceAll = [this](const std::vector<FileMatches>& files, const Matcher& matcher, const std::string& with) {
        return replaceInFiles(files, matcher, with);
    };
    findInFiles_->onShowToolWindow = [this](bool show) { setFindWindowVisible(show); };
    findInFiles_->onMessage = [this](const std::string& text) { message(text); };
    editors_->onShortcut = [this](Rml::Event& event) { return runEditorShortcut(event); };
    editors_->onConflict = [this](EditorTab& tab) { showConflict(tab); };
    project_ = std::make_unique<ProjectView>(app_, document_->GetElementById("project-panel"));

    editors_->onMessage = [this](const std::string& text) { message(text); };
    editors_->onOpened = [this](const fs::path& path) { noteRecentFile(path); };
    editors_->onSaved = [this](const fs::path& path) {
        // Saving a settings file applies it
        if (path == settings_.userFile() || (hasProject() && path == root_ / ".codeman" / "settings.json"))
            settings_.reload();
    };
    // After the key or click is done with: Enter also sends a "\n" that the editor would type once it has focus
    project_->onOpen = [this](const fs::path& path) {
        app_.post([this, path, alive = std::weak_ptr<char>(alive_)] {
            if (!alive.expired())
                openFile(path);
        });
    };
    project_->onMessage = [this](const std::string& text) { message(text); };
    project_->onRenamed = [this](const fs::path& from, const fs::path& to) {
        editors_->renamed(from, to);
        startScan();
    };
    project_->onDeleted = [this](const fs::path& path) {
        editors_->deleted(path);
        startScan();
    };

    settings_.loadUser(dataDir_ / "settings.json");
    settings_.onChange([this] { applySettings(); });
    addCommands();
    applySettings();

    // Shortcuts: keys the focused control didn't use bubble up to here
    listen(document_, Rml::EventId::Keydown, [this](Rml::Event& event) { onKeyDown(event); });
    listen(document_, Rml::EventId::Keyup, [this](Rml::Event& event) { keymap_.keyUp(KeyChord::fromEvent(event)); });

    Rml::Element* menuBar = document_->GetElementById("menus");
    for (int i = 0; i < menuBar->GetNumChildren(); ++i) {
        Rml::Element* title = menuBar->GetChild(i);
        const Rml::Variant* menu = title->GetAttribute("data-menu");
        if (!menu)
            continue;
        listen(title, Rml::EventId::Mousedown, [this, title, name = menu->Get<Rml::String>()](Rml::Event& event) {
            if (event.GetParameter<int>("button", 0) == 0)
                openMenu(name, title);
        });
    }
    listen(document_->GetElementById("search-button"), Rml::EventId::Click, [this](Rml::Event&) { searchEverywhere(); });
    listen(document_->GetElementById("settings-button"), Rml::EventId::Click, [this](Rml::Event&) { showSettings(); });
    listen(document_->GetElementById("open-folder"), Rml::EventId::Click, [this](Rml::Event&) { pickFolder(); });

    listen(document_->GetElementById("bottom-close"), Rml::EventId::Click, [this](Rml::Event&) { setFindWindowVisible(false); });
    listen(document_->GetElementById("bottom-splitter"), Rml::EventId::Drag, [this](Rml::Event& event) {
        Rml::Element* workspace = document_->GetElementById("workspace");
        const float bottom = workspace->GetAbsoluteOffset(Rml::BoxArea::Border).y + workspace->GetBox().GetSize(Rml::BoxArea::Border).y;
        const float height = (bottom - event.GetParameter<float>("mouse_y", 0.f)) / app_.window().dpRatio();
        bottomHeight_ = std::clamp(height, 80.f, 900.f);
        document_->GetElementById("bottom-panel")->SetProperty("height", std::to_string(int(bottomHeight_)) + "dp");
    });
    for (const char* id : {"status-ending", "status-encoding", "status-caret", "status-readonly"})
        listen(document_->GetElementById(id), Rml::EventId::Click, [this, id](Rml::Event& event) {
            statusMenu(id, event.GetCurrentElement());
        });

    Rml::Element* splitter = document_->GetElementById("project-splitter");
    listen(splitter, Rml::EventId::Drag, [this](Rml::Event& event) {
        Rml::Element* panel = document_->GetElementById("project-panel");
        const float x = event.GetParameter<float>("mouse_x", 0.f) - panel->GetAbsoluteOffset(Rml::BoxArea::Border).x;
        setProjectWidth(x / app_.window().dpRatio());
    });

    showWelcome();
}

Workbench::~Workbench()
{
    alive_.reset();
    findInFiles_.reset();
    if (scanThread_.joinable())
        scanThread_.join();
}

// --- Commands, menus and keys ---

void Workbench::addCommands()
{
    auto editor = [this] { return editors_->active() ? editors_->active()->editor : nullptr; };
    auto haveEditor = [this] { return editors_->active() != nullptr; };
    auto haveProject = [this] { return hasProject(); };

    commands_.add({"file.openFolder", "Open Folder…", "File", [this] { pickFolder(); }, {}, "folder"});
    commands_.add({"file.openRecent", "Open Recent…", "File",
                   [this] { openRecentMenu(document_->GetElementById("menus")->GetChild(0)); },
                   [this] { return !recent_.all().empty(); }, "clock"});
    commands_.add({"file.newFile", "New File…", "File", [this] { project_->newFile(); }, haveProject, "file-text"});
    commands_.add({"file.newFolder", "New Folder…", "File", [this] { project_->newFolder(); }, haveProject});
    commands_.add({"file.save", "Save", "File",
                   [this] {
                       if (EditorTab* tab = editors_->active(); tab && editors_->save(*tab))
                           status("Saved " + tab->path.filename().string());
                   },
                   haveEditor});
    commands_.add({"file.saveAll", "Save All", "File",
                   [this] {
                       const int saved = editors_->saveAll();
                       status(saved == 1 ? "Saved 1 file" : "Saved " + std::to_string(saved) + " files");
                   },
                   haveEditor});
    commands_.add({"editor.close", "Close Tab", "File", [this] { editors_->closeActive(); }, haveEditor, "x"});
    commands_.add({"file.closeProject", "Close Project", "File", [this] { closeProject(); }, haveProject});
    commands_.add({"app.settings", "Settings…", "File", [this] { showSettings(); }, {}, "settings"});
    commands_.add({"app.openSettingsFile", "Open settings.json", "File", [this] { openUserSettings(); }});
    commands_.add({"app.showDefaultSettings", "Show Default Settings", "Help", [this] {
                       const fs::path file = dataDir_ / "default-settings.jsonc";
                       writeFileAtomically(file, std::string("// CodeMan's defaults. Change them in settings.json, not here: "
                                                             "this file is written again each time\n") +
                                                     Settings::defaultsText());
                       openFile(file);
                   }});
    commands_.add({"app.quit", "Exit", "File", [this] { app_.quit(); }});

    auto writable = [this] { return editors_->active() && !editors_->active()->editor->readOnly(); };
    // An editing command on the active editor's model
    auto edit = [this, writable](const char* id, const char* title, const char* category, void (EditModel::*action)(),
                                 bool changesText = true) {
        commands_.add({id, title, category,
                       [this, action] {
                           if (EditorTab* tab = editors_->active())
                               tab->editor->run([action](EditModel& m) { (m.*action)(); });
                       },
                       changesText ? std::function<bool()>(writable) : std::function<bool()>([this] { return editors_->active() != nullptr; })});
    };
    commands_.add({"edit.undo", "Undo", "Edit", [editor] { editor()->undo(); }, writable});
    commands_.add({"edit.redo", "Redo", "Edit", [editor] { editor()->redo(); }, writable});
    commands_.add({"edit.cut", "Cut", "Edit", [editor] { editor()->cut(); }, haveEditor});
    commands_.add({"edit.copy", "Copy", "Edit", [editor] { editor()->copy(); }, haveEditor, "copy"});
    commands_.add({"edit.paste", "Paste", "Edit", [editor] { editor()->paste(); }, writable});
    commands_.add({"edit.selectAll", "Select All", "Edit", [editor] { editor()->selectAll(); }, haveEditor});
    edit("edit.duplicate", "Duplicate Line or Selection", "Edit", &EditModel::duplicate);
    edit("edit.deleteLine", "Delete Line", "Edit", &EditModel::deleteLines);
    edit("edit.joinLines", "Join Lines", "Edit", &EditModel::joinLines);
    edit("edit.toggleCase", "Toggle Case", "Edit", &EditModel::toggleCase);
    edit("edit.commentLine", "Comment with Line Comment", "Code", &EditModel::toggleLineComment);
    edit("edit.commentBlock", "Comment with Block Comment", "Code", &EditModel::toggleBlockComment);
    edit("edit.extendSelection", "Extend Selection", "Selection", &EditModel::extendSelection, false);
    edit("edit.shrinkSelection", "Shrink Selection", "Selection", &EditModel::shrinkSelection, false);
    edit("edit.unselectOccurrence", "Unselect Occurrence", "Selection", &EditModel::unselectOccurrence, false);
    edit("edit.selectAllOccurrences", "Select All Occurrences", "Selection", &EditModel::selectAllOccurrences, false);
    commands_.add({"edit.selectNextOccurrence", "Add Selection for Next Occurrence", "Selection",
                   [editor] { editor()->run([](EditModel& m) { m.selectNextOccurrence(); }); }, haveEditor});
    commands_.add({"edit.addCaretAbove", "Add Caret Above", "Selection",
                   [editor] { editor()->run([](EditModel& m) { m.addCaretVertically(-1); }); }, haveEditor});
    commands_.add({"edit.addCaretBelow", "Add Caret Below", "Selection",
                   [editor] { editor()->run([](EditModel& m) { m.addCaretVertically(1); }); }, haveEditor});
    commands_.add({"edit.moveLineUp", "Move Line Up", "Selection",
                   [editor] { editor()->run([](EditModel& m) { m.moveLines(-1); }); }, writable});
    commands_.add({"edit.moveLineDown", "Move Line Down", "Selection",
                   [editor] { editor()->run([](EditModel& m) { m.moveLines(1); }); }, writable});
    commands_.add({"edit.newLineAbove", "Start New Line Before Current", "Code",
                   [editor] { editor()->run([](EditModel& m) { m.startNewLine(true); }); }, writable});
    commands_.add({"edit.matchingBracket", "Move Caret to Matching Brace", "Navigate",
                   [editor] {
                       EditorElement* e = editor();
                       if (const auto pair = e->model().bracketPair(e->caret())) {
                           // From either bracket to the other; from inside the closing one, to just past the opening
                           const std::size_t caret = e->caret();
                           e->setCaret(caret == pair->first || caret == pair->first + 1 ? pair->second : pair->first);
                       }
                   },
                   haveEditor});
    commands_.add({"edit.indent", "Indent", "Code", [editor] { editor()->run([](EditModel& m) { m.tab(); }); }, writable});
    commands_.add({"edit.unindent", "Unindent", "Code", [editor] { editor()->run([](EditModel& m) { m.unindent(); }); }, writable});

    // Find
    commands_.add({"find.find", "Find…", "Edit", [this, editor] { editors_->findBar().open(editor(), false); }, haveEditor, "search"});
    commands_.add({"find.replace", "Replace…", "Edit", [this, editor] { editors_->findBar().open(editor(), true); }, writable});
    commands_.add({"find.next", "Find Next", "Edit",
                   [this, editor] {
                       editors_->findBar().attach(editor());
                       editors_->findBar().next();
                   },
                   haveEditor});
    commands_.add({"find.previous", "Find Previous", "Edit",
                   [this, editor] {
                       editors_->findBar().attach(editor());
                       editors_->findBar().previous();
                   },
                   haveEditor});
    auto selectedLine = [this]() -> std::string {
        EditorTab* tab = editors_->active();
        if (!tab || tab->editor->model().primary().empty())
            return {};
        const std::string text = tab->editor->model().selectedText();
        return text.find('\n') == std::string::npos && text.size() < 300 ? text : std::string();
    };
    commands_.add({"find.inFiles", "Find in Files…", "Edit",
                   [this, selectedLine] { findInFiles_->open(root_, selectedLine(), false); }, haveProject, "search"});
    commands_.add({"find.replaceInFiles", "Replace in Files…", "Edit",
                   [this, selectedLine] { findInFiles_->open(root_, selectedLine(), true); }, haveProject});

    // File properties
    commands_.add({"file.reload", "Reload from Disk", "File",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editors_->reload(*tab);
                   },
                   haveEditor});
    commands_.add({"file.toggleReadOnly", "Read-Only", "File",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editors_->setReadOnly(*tab, !tab->editor->readOnly());
                   },
                   haveEditor});
    commands_.add({"file.lineEndingLF", "Line Endings: LF (Unix and macOS)", "File",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editors_->setLineEnding(*tab, false);
                   },
                   writable});
    commands_.add({"file.lineEndingCRLF", "Line Endings: CRLF (Windows)", "File",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editors_->setLineEnding(*tab, true);
                   },
                   writable});

    commands_.add({"view.toggleProject", "Project", "View", [this] { toggleProject(); }, haveProject, "sidebar"});
    commands_.add({"view.splitRight", "Split Right", "View", [this] { editors_->splitRight(); }, haveEditor});
    commands_.add({"view.unsplit", "Unsplit", "View", [this] { editors_->unsplit(); },
                   [this] { return editors_->groupCount() > 1; }});
    commands_.add({"view.toggleDark", "Dark Mode", "View",
                   [this] { settings_.set("theme.dark", !settings_.get("theme.dark", true)); }});
    commands_.add({"view.focusEditor", "Focus Editor", "View",
                   [this] {
                       if (editors_->findBar().visible())
                           editors_->findBar().close();
                       else
                           editors_->focusActive();
                   },
                   haveEditor});
    commands_.add({"view.toggleFind", "Find Window", "View", [this] { setFindWindowVisible(!findWindowVisible_); }, haveProject});
    commands_.add({"view.softWrap", "Soft-Wrap", "View",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editors_->setSoftWrap(*tab, !tab->editor->softWrap());
                   },
                   haveEditor});

    commands_.add({"navigate.searchEverywhere", "Search Everywhere", "Navigate", [this] { searchEverywhere(); }, {}, "search"});
    commands_.add({"navigate.gotoFile", "Go to File…", "Navigate", [this] { gotoFile(); }, haveProject, "file-text"});
    commands_.add({"navigate.findAction", "Find Action…", "Navigate", [this] { findAction(); }});
    commands_.add({"navigate.recentFiles", "Recent Files…", "Navigate", [this] { recentFiles(); }, haveProject, "clock"});
    commands_.add({"navigate.gotoLine", "Go to Line:Column…", "Navigate", [this] { gotoLine(); }, haveEditor});
    commands_.add({"editor.nextTab", "Next Tab", "Navigate", [this] { editors_->cycle(1); }, haveEditor});
    commands_.add({"editor.previousTab", "Previous Tab", "Navigate", [this] { editors_->cycle(-1); }, haveEditor});
    commands_.add({"project.reveal", "Select in Project", "Navigate", [this] { revealActive(); },
                   [this] { return hasProject() && editors_->active(); }});

    commands_.add({"help.about", "About CodeMan", "Help", [this] { showAbout(); }, {}, "info"});
}

void Workbench::openMenu(const std::string& menu, Rml::Element* anchor)
{
    const auto it = std::find_if(menus.begin(), menus.end(), [&](const auto& m) { return m.first == menu; });
    if (it == menus.end())
        return;
    std::vector<tmui::MenuItem> items;
    for (const std::string& id : it->second) {
        const Command* command = commands_.find(id);
        if (!command)
            continue;
        tmui::MenuItem item;
        item.text = command->title;
        item.icon = command->icon;
        item.enabled = commands_.isEnabled(id);
        item.trailingText = id == "navigate.searchEverywhere" ? "Double Shift" : keymap_.shortcutText(id);
        if (id == "view.toggleProject")
            item.selected = hasProject() && projectVisible_;
        if (id == "view.toggleDark")
            item.selected = settings_.get("theme.dark", true);
        if (id == "view.toggleFind")
            item.selected = findWindowVisible_;
        if (id == "view.softWrap")
            item.selected = editors_->active() && editors_->active()->editor->softWrap();
        if (id == "file.toggleReadOnly")
            item.selected = editors_->active() && editors_->active()->editor->readOnly();
        if (id == "file.lineEndingLF" || id == "file.lineEndingCRLF")
            item.selected = editors_->active() && editors_->active()->crlf == (id == "file.lineEndingCRLF");
        if (id == "file.openRecent")
            item.onClick = [this, anchor] { openRecentMenu(anchor); };
        else
            item.onClick = [this, id] { commands_.run(id); };
        items.push_back(std::move(item));
    }
    anchor->SetClass("cm-open", true);
    tmui::openMenu(anchor, std::move(items),
                   {.offsetY = 2.f, .minWidth = 260.f, .onClose = [anchor] { anchor->SetClass("cm-open", false); }});
}

void Workbench::openRecentMenu(Rml::Element* anchor)
{
    std::vector<tmui::MenuItem> items;
    for (const RecentProject& project : recent_.all())
        items.push_back({.text = project.name, .onClick = [this, path = project.path] { openProject(path); },
                         .icon = "folder", .trailingText = project.path, .selected = fs::path(project.path) == root_});
    if (items.empty())
        return;
    tmui::openMenu(anchor, std::move(items), {.offsetY = 2.f, .minWidth = 320.f});
}

void Workbench::onKeyDown(Rml::Event& event)
{
    const KeyChord chord = KeyChord::fromEvent(event);
    if (keymap_.doubleShift(chord)) {
        commands_.run("navigate.searchEverywhere");
        event.StopPropagation();
        return;
    }
    const std::string id = keymap_.commandFor(chord);
    // edit.* keys belong to whatever has focus: the editor ran them already (runEditorShortcut), text fields do their own
    if (id.empty() || id.rfind("edit.", 0) == 0)
        return;
    if (commands_.run(id))
        event.StopPropagation();
}

bool Workbench::runEditorShortcut(Rml::Event& event)
{
    const std::string id = keymap_.commandFor(KeyChord::fromEvent(event));
    return !id.empty() && id.rfind("edit.", 0) == 0 && commands_.run(id);
}

// --- Settings ---

Excludes Workbench::excludes() const { return Excludes(excludePatterns_); }

void Workbench::applySettings()
{
    tmui::ThemeSettings theme = app_.theme().settings();
    theme.palette = settings_.get("theme.palette", std::string("bench"));
    theme.dark = settings_.get("theme.dark", true);
    const std::string key = theme.palette + (theme.dark ? "/dark" : "/light");
    if (key != themeKey_) {
        themeKey_ = key;
        app_.theme().setSettings(theme);
        app_.applyTheme();
        editors_->setColors(app_.theme().colors());
    }
    keymap_ = Keymap::defaults();
    keymap_.applyOverrides(settings_.value("keybindings"));
    editors_->emptyHints = {{"Search Everywhere", "Double Shift"},
                            {"Go to File", keymap_.shortcutText("navigate.gotoFile")},
                            {"Find Action", keymap_.shortcutText("navigate.findAction")},
                            {"Recent Files", keymap_.shortcutText("navigate.recentFiles")},
                            {"Project", keymap_.shortcutText("view.toggleProject")}};
    EditorSettings editor;
    editor.tabSize = std::clamp(settings_.get("editor.tabSize", 4), 1, 16);
    editor.insertSpaces = settings_.get("editor.insertSpaces", true);
    editor.softWrap = settings_.get("editor.softWrap", false);
    editor.softWrapFiles = settings_.get("editor.softWrapFiles", std::vector<std::string>{});
    editor.largeFileBytes = std::uintmax_t(std::max(1.0, settings_.get("files.largeFileMB", 20.0)) * 1024 * 1024);
    editor.readOnlyBytes = std::uintmax_t(std::max(1.0, settings_.get("files.readOnlyMB", 200.0)) * 1024 * 1024);
    editors_->setSettings(editor);

    auto patterns = settings_.get("files.exclude", std::vector<std::string>{});
    if (patterns != excludePatterns_) {
        excludePatterns_ = std::move(patterns);
        if (hasProject()) {
            project_->setExcludes(excludes());
            startScan();
        }
    }
    if (!settings_.error().empty())
        message(settings_.error());
}

void Workbench::openUserSettings()
{
    const fs::path file = settings_.userFile();
    std::error_code ec;
    if (!fs::exists(file, ec))
        writeFileAtomically(file, "{\n    // Your settings: they go over CodeMan's defaults (Help > Show Default Settings).\n"
                                  "    // Saving this file applies them.\n}\n");
    openFile(file);
}

void Workbench::showSettings()
{
    tmui::Dialog dialog = tmui::Dialog::open(app_.context(), {.title = "Settings", .maxWidth = 520.f});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* list = addDiv(content, "cm-settings");

    auto row = [&](const char* label) {
        Rml::Element* r = addDiv(list, "cm-setting-row");
        Rml::Element* text = addDiv(r, "tm-body");
        text->SetInnerRML(label);
        return r;
    };

    std::vector<tmui::Option> palettes;
    for (const tmui::Palette& palette : tmui::Palettes::all())
        palettes.push_back({.value = palette.id, .label = palette.name});
    tmui::Segmented(row("Colors"), palettes, settings_.get("theme.palette", std::string("bench")))
        .onSelect([this](const std::string& value) { settings_.set("theme.palette", value); });
    tmui::Segmented(row("Mode"), {{.value = "dark", .label = "Dark"}, {.value = "light", .label = "Light"}},
                    settings_.get("theme.dark", true) ? "dark" : "light")
        .onSelect([this](const std::string& value) { settings_.set("theme.dark", value == "dark"); });
    tmui::Segmented(row("Tab size"), {{.value = "2", .label = "2"}, {.value = "4", .label = "4"}, {.value = "8", .label = "8"}},
                    std::to_string(settings_.get("editor.tabSize", 4)))
        .onSelect([this](const std::string& value) { settings_.set("editor.tabSize", std::stoi(value)); });
    tmui::Switch(row("Tab key inserts spaces"), settings_.get("editor.insertSpaces", true), "Tab key inserts spaces")
        .onChange([this](bool on) { settings_.set("editor.insertSpaces", on); });
    tmui::Switch(row("Soft-wrap lines"), settings_.get("editor.softWrap", false), "Soft-wrap lines")
        .onChange([this](bool on) { settings_.set("editor.softWrap", on); });
    tmui::Segmented(row("Save files"),
                    {{.value = "afterDelayAndFocusLoss", .label = "Pause or focus loss"},
                     {.value = "afterDelay", .label = "After a pause"},
                     {.value = "onFocusLoss", .label = "On focus loss"},
                     {.value = "off", .label = "Only by hand"}},
                    settings_.get("files.autoSave", std::string("afterDelayAndFocusLoss")))
        .onSelect([this](const std::string& value) { settings_.set("files.autoSave", value); });

    Rml::Element* note = addDiv(list, "tm-caption tm-muted");
    note->SetInnerRML(escapeRml("Everything else, including shortcuts and excluded files, is in settings.json. A project "
                                "can have its own in .codeman/settings.json."));

    dialog.addAction("Open settings.json", {.variant = tmui::Variant::Ghost}, [this] { openUserSettings(); });
    dialog.addAction("Done", {.variant = tmui::Variant::Primary}, [] {});
}

void Workbench::showAbout()
{
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "CodeMan",
                         .description = "An IDE for C and C++, with Kotlin and Java to come. Version 0.2, Phase 2: the "
                                        "editor core. Built on Tm-UI-Kit-Cpp, RmlUi, SDL and tree-sitter."});
    dialog.addAction("OK", {.variant = tmui::Variant::Primary}, [] {});
}

// --- Welcome screen and projects ---

void Workbench::showWelcome()
{
    document_->GetElementById("welcome")->SetClass("cm-hidden", hasProject());
    document_->GetElementById("workspace")->SetClass("cm-hidden", !hasProject());
    setText(document_->GetElementById("project-name"), hasProject() ? root_.filename().string() : "");
    if (!hasProject())
        renderRecent();
}

void Workbench::renderRecent()
{
    Rml::Element* list = document_->GetElementById("recent-list");
    list->SetInnerRML("");
    if (recent_.all().empty()) {
        Rml::Element* empty = addDiv(list, "cm-recent-empty tm-body tm-muted");
        empty->SetInnerRML("None yet");
        return;
    }
    for (const RecentProject& project : recent_.all()) {
        std::error_code ec;
        const bool exists = fs::is_directory(project.path, ec);
        tmui::ListRow(list, {.title = project.name, .subtitle = exists ? project.path : "Not found: " + project.path,
                             .icon = "folder"})
            .onClick([this, path = project.path] { app_.post([this, path] { openProject(path); }); });
    }
}

void Workbench::pickFolder()
{
    tmui::platform()->pickFolder({.title = "Open Folder", .acceptLabel = "Open",
                                  .startIn = hasProject() ? root_.parent_path().string() : std::string()},
                                 [this, alive = std::weak_ptr<char>(alive_)](std::string path) {
                                     if (!alive.expired() && !path.empty())
                                         openProject(path);
                                 });
}

bool Workbench::openProject(const fs::path& path)
{
    std::error_code ec;
    if (!fs::is_directory(path, ec)) {
        message("Folder not found: " + path.string());
        recent_.remove(path.string());
        if (!hasProject())
            renderRecent();
        return false;
    }
    if (hasProject())
        closeProject();

    root_ = fs::weakly_canonical(fs::absolute(path), ec).lexically_normal();
    if (ec || root_.empty())
        root_ = fs::absolute(path).lexically_normal();
    if (!root_.has_filename())
        root_ = root_.parent_path();
    ++generation_;
    recent_.opened(root_);
    settings_.loadProject(root_ / ".codeman" / "settings.json");

    sessionFile_ = sessionFileFor(dataDir_, root_);
    const Session session = loadSession(sessionFile_);
    recentFiles_ = session.recentFiles;

    project_->setRoot(root_, excludes());
    project_->tree()->expandPaths(session.expandedFolders);
    project_->refresh({});
    setProjectWidth(session.projectWidth);
    setProjectVisible(session.projectVisible);
    showWelcome();

    // The files that were open, in their groups
    for (const SessionFile& file : session.files) {
        const fs::path full = root_ / fs::path(file.path);
        if (EditorTab* tab = editors_->open(full, std::min(file.group, editors_->groupCount()), false)) {
            tab->editor->setCaret(std::min(file.caret, tab->editor->buffer().length()));
            pendingScroll_.push_back({tab->path, file.scroll});
        }
    }
    editors_->setSplitRatio(session.splitRatio);
    for (int g = editors_->groupCount() - 1; g >= 0; --g) {
        const std::string active = g < int(session.active.size()) ? session.active[std::size_t(g)] : "";
        int group = 0, index = 0;
        if (!active.empty() && editors_->find(root_ / fs::path(active), &group, &index))
            editors_->activate(group, index, false);
    }
    if (session.activeGroup < editors_->groupCount()) {
        const auto tabs = editors_->tabs(session.activeGroup);
        if (!tabs.empty())
            editors_->activate(session.activeGroup, editors_->activeIndex(session.activeGroup), false);
    }
    if (editors_->active())
        editors_->focusActive();
    else
        project_->focus();

    watcher_ = FileWatcher::start(
        root_, [this](std::function<void()> task) { app_.post(std::move(task)); },
        [this](const std::set<fs::path>& folders) { onDiskChange(folders); });
    if (!watcher_)
        status("Not watching the project for changes; use Reload from Disk in the tree");
    startScan();
    return true;
}

void Workbench::closeProject()
{
    if (!hasProject())
        return;
    quick_.close();
    findInFiles_->close();
    setFindWindowVisible(false);
    saveSessionNow();
    editors_->closeAll();
    watcher_.reset();
    project_->clear();
    index_.setFiles({});
    ++generation_;
    root_.clear();
    recentFiles_.clear();
    pendingScroll_.clear();
    settings_.loadProject({});
    showWelcome();
}

void Workbench::shutdown()
{
    if (!hasProject()) {
        editors_->saveAll(); // settings.json opened from the welcome screen
        return;
    }
    saveSessionNow();
    editors_->saveAll();
}

std::string Workbench::relative(const fs::path& path) const
{
    const fs::path rel = path.lexically_relative(root_);
    if (rel.empty() || *rel.begin() == "..")
        return path.generic_string(); // outside the project: keep it whole
    return rel.generic_string();
}

Session Workbench::captureSession()
{
    Session session;
    session.groups = editors_->groupCount();
    session.active.assign(std::size_t(session.groups), "");
    for (int g = 0; g < session.groups; ++g) {
        const auto tabs = editors_->tabs(g);
        for (EditorTab* tab : tabs)
            session.files.push_back({relative(tab->path), tab->editor->caret(), tab->editor->scrollY(), g});
        const int active = editors_->activeIndex(g);
        if (active >= 0)
            session.active[std::size_t(g)] = relative(tabs[std::size_t(active)]->path);
    }
    session.activeGroup = editors_->activeGroup();
    if (FileTree* tree = project_->tree())
        session.expandedFolders = tree->expandedPaths();
    session.recentFiles = recentFiles_;
    session.projectWidth = projectWidth_;
    session.splitRatio = editors_->splitRatio();
    session.projectVisible = projectVisible_;
    return session;
}

void Workbench::saveSessionNow()
{
    if (hasProject() && !saveSession(sessionFile_, captureSession()))
        std::fprintf(stderr, "codeman: couldn't save the session to %s\n", sessionFile_.string().c_str());
}

// --- Files ---

void Workbench::openFile(const fs::path& path)
{
    EditorTab* tab = editors_->open(path);
    if (tab && hasProject())
        status(relative(tab->path));
}

void Workbench::noteRecentFile(const fs::path& path)
{
    const std::string rel = relative(path);
    recentFiles_.erase(std::remove(recentFiles_.begin(), recentFiles_.end(), rel), recentFiles_.end());
    recentFiles_.insert(recentFiles_.begin(), rel);
    if (recentFiles_.size() > 50)
        recentFiles_.resize(50);
}

bool Workbench::isExcluded(const fs::path& path) const
{
    const fs::path rel = path.lexically_relative(root_);
    if (rel.empty() || *rel.begin() == "..")
        return false;
    const Excludes patterns = excludes();
    for (const fs::path& part : rel)
        if (patterns.matches(part.string()))
            return true;
    return false;
}

void Workbench::onDiskChange(const std::set<fs::path>& changed)
{
    if (!hasProject())
        return;
    std::set<fs::path> folders;
    bool projectSettings = false;
    for (const fs::path& path : changed) {
        if (path.lexically_relative(root_).generic_string().rfind(".codeman", 0) == 0)
            projectSettings = true;
        if (!isExcluded(path))
            folders.insert(path);
    }
    if (projectSettings)
        settings_.reload();
    if (folders.empty())
        return;
    project_->refresh(folders);
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            editors_->checkDisk(tab->path);
    startScan();
}

void Workbench::startScan()
{
    if (!hasProject())
        return;
    if (scanning_) {
        rescan_ = true;
        return;
    }
    if (scanThread_.joinable())
        scanThread_.join();
    scanning_ = true;
    const int generation = generation_;
    scanThread_ = std::thread([this, root = root_, patterns = excludes(), generation, alive = std::weak_ptr<char>(alive_)] {
        std::vector<std::string> files = FileIndex::scan(root, patterns);
        app_.post([this, files = std::move(files), generation, alive]() mutable {
            if (alive.expired())
                return;
            scanning_ = false;
            if (generation == generation_)
                index_.setFiles(std::move(files));
            if (rescan_ || generation != generation_) {
                rescan_ = false;
                startScan();
            }
        });
    });
}

// --- Finding things ---

std::vector<QuickItem> Workbench::fileItems(const std::string& query, std::size_t count)
{
    std::vector<QuickItem> items;
    for (FileIndex::Result& result : index_.search(query, count)) {
        // Show the name with its folder after it, matching on the whole path
        const std::size_t slash = result.path.rfind('/');
        const std::size_t nameStart = slash == std::string::npos ? 0 : slash + 1;
        QuickItem item;
        item.section = "Files";
        item.text = result.path.substr(nameStart);
        item.detail = nameStart > 0 ? result.path.substr(0, nameStart - 1) : "";
        for (int p : result.positions)
            if (p >= int(nameStart))
                item.positions.push_back(p - int(nameStart));
        item.run = [this, path = root_ / fs::path(result.path)] { openFile(path); };
        items.push_back(std::move(item));
    }
    return items;
}

std::vector<QuickItem> Workbench::actionItems(const std::string& query, std::size_t count)
{
    struct Scored {
        int score;
        QuickItem item;
    };
    std::vector<Scored> scored;
    for (const Command& command : commands_.all()) {
        FuzzyMatch match = fuzzyMatch(query, command.title);
        if (!match.matched)
            continue;
        QuickItem item;
        item.section = "Actions";
        item.text = command.title;
        item.detail = command.category;
        const std::string keys = command.id == "navigate.searchEverywhere" ? "Double Shift" : keymap_.shortcutText(command.id);
        if (!keys.empty())
            item.detail += "  ·  " + keys;
        item.positions = std::move(match.positions);
        item.enabled = commands_.isEnabled(command.id);
        item.run = [this, id = command.id] { commands_.run(id); };
        scored.push_back({match.score + (item.enabled ? 1000 : 0), std::move(item)});
    }
    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.score > b.score; });
    std::vector<QuickItem> items;
    for (std::size_t i = 0; i < scored.size() && i < count; ++i)
        items.push_back(std::move(scored[i].item));
    return items;
}

void Workbench::gotoFile(std::string query)
{
    quick_.open("Go to File", indexing() && index_.files().empty() ? "Indexing the project…" : "File name", [this](const std::string& q) {
        return fileItems(q, 60);
    }, std::move(query));
}

void Workbench::findAction(std::string query)
{
    quick_.open("Find Action", "Action name", [this](const std::string& q) { return actionItems(q, 60); }, std::move(query));
}

void Workbench::searchEverywhere()
{
    quick_.open("Search Everywhere", "Files and actions", [this](const std::string& q) {
        std::vector<QuickItem> items;
        if (hasProject())
            items = fileItems(q, q.empty() ? 0 : 30);
        if (q.empty() && hasProject()) {
            // Nothing typed yet: the files opened last
            for (const std::string& file : recentFiles_) {
                if (items.size() >= 10)
                    break;
                const std::size_t slash = file.rfind('/');
                QuickItem item{.section = "Recent files", .text = slash == std::string::npos ? file : file.substr(slash + 1),
                               .detail = slash == std::string::npos ? "" : file.substr(0, slash)};
                item.run = [this, path = root_ / fs::path(file)] { openFile(path); };
                items.push_back(std::move(item));
            }
        }
        for (QuickItem& item : actionItems(q, q.empty() ? 12 : 15))
            items.push_back(std::move(item));
        return items;
    });
}

void Workbench::recentFiles()
{
    quick_.open("Recent Files", "File name", [this](const std::string& q) {
        std::vector<QuickItem> items;
        const fs::path current = editors_->active() ? editors_->active()->path : fs::path();
        for (const std::string& file : recentFiles_) {
            const fs::path path = root_ / fs::path(file);
            std::error_code ec;
            if (path == current || !fs::exists(path, ec))
                continue;
            FuzzyMatch match = fuzzyMatch(q, file);
            if (!match.matched)
                continue;
            const std::size_t slash = file.rfind('/');
            const std::size_t nameStart = slash == std::string::npos ? 0 : slash + 1;
            QuickItem item{.text = file.substr(nameStart), .detail = nameStart ? file.substr(0, nameStart - 1) : ""};
            for (int p : match.positions)
                if (p >= int(nameStart))
                    item.positions.push_back(p - int(nameStart));
            item.run = [this, path] { openFile(path); };
            items.push_back(std::move(item));
        }
        return items;
    });
}

// --- Layout ---

void Workbench::setProjectVisible(bool visible)
{
    projectVisible_ = visible;
    document_->GetElementById("project-panel")->SetClass("cm-hidden", !visible);
    document_->GetElementById("project-splitter")->SetClass("cm-hidden", !visible);
}

void Workbench::setProjectWidth(float width)
{
    projectWidth_ = std::clamp(width, 160.f, 900.f);
    document_->GetElementById("project-panel")->SetProperty("width", std::to_string(int(projectWidth_)) + "dp");
}

void Workbench::toggleProject()
{
    // Like IntelliJ's Alt+1: show and focus the tree; from the tree, hide it and go back to the editor
    Rml::Element* tree = document_->GetElementById("project-tree");
    const bool focused = tree->IsPseudoClassSet("focus");
    if (projectVisible_ && focused) {
        setProjectVisible(false);
        editors_->focusActive();
    } else {
        setProjectVisible(true);
        project_->focus();
    }
}

void Workbench::revealActive()
{
    EditorTab* tab = editors_->active();
    if (!tab)
        return;
    setProjectVisible(true);
    if (project_->reveal(tab->path))
        project_->focus();
}

// --- Status ---

void Workbench::message(const std::string& text)
{
    tmui::showSnackbar(app_.context(), text);
    status(text);
}

void Workbench::status(const std::string& text) { statusText_ = text; }

void Workbench::afterFrame()
{
    if (!pendingScroll_.empty()) {
        for (const auto& [path, scroll] : pendingScroll_)
            if (EditorTab* tab = editors_->find(path))
                tab->editor->scrollTo(scroll);
        pendingScroll_.clear();
    }

    const EditorTab* tab = editors_->active();
    auto show = [this](const char* id, std::string text) {
        Rml::Element* element = document_->GetElementById(id);
        for (auto& [shown, value] : shownStatus_)
            if (shown == element) {
                if (value != text) {
                    value = text;
                    setText(element, text);
                }
                return;
            }
        shownStatus_.push_back({element, text});
        setText(element, text);
    };
    show("status-message", statusText_);
    if (tab) {
        const EditorElement& editor = *tab->editor;
        std::string caret = std::to_string(editor.caretLine() + 1) + ":" + std::to_string(editor.caretColumn());
        const std::size_t carets = editor.model().selections().size();
        if (carets > 1)
            caret += " (" + std::to_string(carets) + " carets)";
        else if (!editor.model().primary().empty())
            caret += " (" + std::to_string(editor.model().primary().to() - editor.model().primary().from()) + " chars)";
        show("status-caret", caret);
        show("status-readonly", editor.readOnly() ? "Read-only" : "");
        show("status-ending", tab->crlf ? "CRLF" : "LF");
        show("status-encoding", encodingName(tab->encoding) + (tab->bom && tab->encoding == Encoding::Utf8 ? " BOM" : ""));
        const int size = std::clamp(settings_.get("editor.tabSize", 4), 1, 16);
        show("status-indent", settings_.get("editor.insertSpaces", true) ? std::to_string(size) + " spaces"
                                                                          : "Tab size " + std::to_string(size));
        show("status-language", tab->language);
    } else {
        for (const char* id : {"status-caret", "status-readonly", "status-ending", "status-encoding", "status-indent", "status-language"})
            show(id, "");
    }

    std::string title = "CodeMan";
    if (hasProject()) {
        title = root_.filename().string();
        if (tab)
            title += " – " + relative(tab->path) + (tab->dirty() ? " •" : "");
    }
    if (title != shownTitle_) {
        shownTitle_ = title;
        SDL_SetWindowTitle(app_.window().sdlWindow(), title.c_str());
    }
}

// --- Phase 2: find, line jumps, conflicts, autosave ---

void Workbench::openAt(const fs::path& path, std::size_t offset, std::size_t length)
{
    EditorTab* tab = editors_->open(path);
    if (!tab)
        return;
    const std::size_t size = tab->editor->buffer().length();
    tab->editor->select(std::min(offset, size), std::min(offset + length, size));
    tab->editor->revealCaret(true);
    tab->editor->focusEditor();
    if (hasProject())
        status(relative(tab->path));
}

void Workbench::gotoLine()
{
    EditorTab* tab = editors_->active();
    if (!tab)
        return;
    EditorElement* editor = tab->editor;
    const std::string current = std::to_string(editor->caretLine() + 1) + ":" + std::to_string(editor->caretColumn());
    tmui::editText(app_.context(),
                   {.label = "Go to Line:Column",
                    .value = current,
                    .hint = "Line, or line:column (1 to " + std::to_string(editor->buffer().lineCount()) + ")",
                    .placeholder = "120:8"},
                   [this, path = tab->path](const std::string& text) {
                       EditorTab* tab = editors_->find(path);
                       if (!tab)
                           return true;
                       long line = 0, column = 1;
                       const int read = std::sscanf(text.c_str(), " %ld%*[:, ]%ld", &line, &column);
                       if (read < 1 || line < 1)
                           return false;
                       EditorElement* editor = tab->editor;
                       const std::size_t l = std::min<std::size_t>(std::size_t(line - 1), editor->buffer().lineCount() - 1);
                       const std::size_t offset = editor->model().offsetAtColumn(l, std::size_t(std::max(1L, column) - 1));
                       editor->setCaret(offset);
                       editor->revealCaret(true);
                       editor->focusEditor();
                       return true;
                   });
}

void Workbench::showConflict(EditorTab& tab)
{
    const fs::path path = tab.path;
    auto dialog = tmui::Dialog::open(app_.context(),
                                     {.title = path.filename().string() + " changed on disk",
                                      .description = "It also has changes here that aren't saved. Load the file from "
                                                     "disk (undo brings your changes back), or keep yours and save over it?",
                                      .dismissOnOutsideClick = false});
    dialog.addAction("Keep Mine", {.variant = tmui::Variant::Secondary}, [this, path, dialog]() mutable {
        dialog.close();
        if (EditorTab* t = editors_->find(path))
            editors_->save(*t);
    });
    dialog.addAction("Load from Disk", {.variant = tmui::Variant::Primary}, [this, path, dialog]() mutable {
        dialog.close();
        if (EditorTab* t = editors_->find(path))
            editors_->reload(*t);
    });
}

void Workbench::setFindWindowVisible(bool visible)
{
    findWindowVisible_ = visible;
    document_->GetElementById("bottom-panel")->SetClass("cm-hidden", !visible);
    document_->GetElementById("bottom-splitter")->SetClass("cm-hidden", !visible);
    if (!visible)
        editors_->focusActive();
}

void Workbench::statusMenu(const std::string& which, Rml::Element* anchor)
{
    EditorTab* tab = editors_->active();
    if (!tab)
        return;
    const fs::path path = tab->path;
    std::vector<tmui::MenuItem> items;
    if (which == "status-ending") {
        for (bool crlf : {false, true}) {
            tmui::MenuItem item;
            item.text = crlf ? "CRLF (Windows)" : "LF (Unix and macOS)";
            item.selected = tab->crlf == crlf;
            item.enabled = !tab->editor->readOnly();
            item.onClick = [this, path, crlf] {
                if (EditorTab* t = editors_->find(path))
                    editors_->setLineEnding(*t, crlf);
            };
            items.push_back(std::move(item));
        }
    } else if (which == "status-encoding") {
        for (Encoding encoding : allEncodings()) {
            tmui::MenuItem item;
            item.text = "Reopen as " + encodingName(encoding);
            item.selected = tab->encoding == encoding;
            item.enabled = !tab->dirty();
            item.onClick = [this, path, encoding] {
                if (EditorTab* t = editors_->find(path))
                    editors_->reload(*t, encoding);
            };
            items.push_back(std::move(item));
        }
        for (Encoding encoding : allEncodings()) {
            if (encoding == tab->encoding)
                continue;
            tmui::MenuItem item;
            item.text = "Convert and save as " + encodingName(encoding);
            item.enabled = !tab->editor->readOnly();
            item.onClick = [this, path, encoding] {
                if (EditorTab* t = editors_->find(path))
                    editors_->convertEncoding(*t, encoding);
            };
            items.push_back(std::move(item));
        }
    } else if (which == "status-caret") {
        commands_.run("navigate.gotoLine");
        return;
    } else if (which == "status-readonly") {
        commands_.run("file.toggleReadOnly");
        return;
    }
    if (items.empty())
        return;
    tmui::openMenu(anchor, std::move(items), {.offsetY = -4.f, .minWidth = 220.f});
}

FindInFilesOptions Workbench::findOptions()
{
    FindInFilesOptions options;
    options.excludes = excludes();
    options.useGitIgnore = settings_.get("search.useGitIgnore", true);
    // Editors' text, saved or not, is what gets searched for open files
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            options.openFiles.emplace(tab->path.lexically_normal(), tab->editor->buffer().snapshot());
    return options;
}

std::size_t Workbench::replaceInFiles(const std::vector<FileMatches>& files, const Matcher& matcher, const std::string& with)
{
    std::size_t replaced = 0;
    std::vector<std::string> failed;
    for (const FileMatches& file : files) {
        if (EditorTab* tab = editors_->find(file.path)) {
            // Open files change in their editor, as one undoable edit, and get saved
            if (tab->editor->readOnly())
                continue;
            const std::string text = tab->editor->buffer().text();
            const auto matches = matcher.findAll(text);
            std::vector<TextEdit> edits;
            for (const MatchRange& m : matches)
                edits.push_back({m.first, m.second, matcher.expand(text, m, with)});
            if (edits.empty())
                continue;
            replaced += edits.size();
            tab->editor->run([&](EditModel& m) { m.apply(std::move(edits)); });
            editors_->save(*tab);
            continue;
        }
        TextFile text = readTextFile(file.path);
        if (!text.ok || text.binary) {
            failed.push_back(file.path.filename().string());
            continue;
        }
        const auto matches = matcher.findAll(text.text);
        if (matches.empty())
            continue;
        std::string out;
        std::size_t at = 0;
        for (const MatchRange& m : matches) {
            out.append(text.text, at, m.first - at);
            out += matcher.expand(text.text, m, with);
            at = m.second;
        }
        out.append(text.text, at, std::string::npos);
        if (text.crlf) {
            // Replacements typed with \n get the file's line breaks
            std::string fixed;
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (out[i] == '\n' && (i == 0 || out[i - 1] != '\r'))
                    fixed += '\r';
                fixed += out[i];
            }
            out = std::move(fixed);
        }
        std::string error;
        if (!writeTextFile(file.path, out, text.bom, text.encoding, &error)) {
            failed.push_back(file.path.filename().string() + " (" + error + ")");
            continue;
        }
        replaced += matches.size();
    }
    if (!failed.empty())
        message("Couldn't replace in " + std::to_string(failed.size()) + (failed.size() == 1 ? " file: " : " files, like ") + failed.front());
    return replaced;
}

void Workbench::saveQuietly()
{
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            if (tab->dirty() && !tab->editor->readOnly())
                editors_->save(*tab);
}

void Workbench::tick()
{
    if (!hasProject())
        return;
    const std::string mode = settings_.get("files.autoSave", std::string("afterDelayAndFocusLoss"));
    const bool onFocus = mode == "onFocusLoss" || mode == "afterDelayAndFocusLoss";
    const bool afterDelay = mode == "afterDelay" || mode == "afterDelayAndFocusLoss";

    const bool focused = (SDL_GetWindowFlags(app_.window().sdlWindow()) & SDL_WINDOW_INPUT_FOCUS) != 0;
    if (focused != windowFocused_) {
        windowFocused_ = focused;
        if (!focused && onFocus)
            saveQuietly();
    }
    // After a pause in typing: a timer per edit, checked against the latest edit when it fires
    if (afterDelay && editors_->lastEdit() != autosavedEdit_) {
        autosavedEdit_ = editors_->lastEdit();
        const int seconds = std::clamp(settings_.get("files.autoSaveDelay", 15), 1, 3600);
        timers_->restart(autosaveTimer_, std::chrono::seconds(seconds), [this, edit = autosavedEdit_] {
            if (editors_->lastEdit() == edit)
                saveQuietly();
        });
    }
}

} // namespace cm
