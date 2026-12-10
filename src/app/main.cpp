// codeman: the IDE.
//
//   codeman [folder]                       opens the folder, or the last project
//   codeman --data-dir dir                 keeps settings and sessions in dir instead of the user's data folder
//   codeman --screenshot out.png [folder]  renders one frame to a PNG and exits
//   codeman --selftest [dir]               drives the app with SDL events, checks what happens, exits 0 if all pass
//   codeman --bench [lines]                startup, opening, typing and scrolling (a 1,000,000-line file) in the full
//                                          workbench; prints timings
//   codeman --bench-json out.json          with --bench: the timings as JSON too, for tests/bench-report.py
//   codeman --version                      prints the version and exits

#include "Workbench.hpp"
#include "core/CrashReports.hpp"
#include "core/Settings.hpp"
#include "core/Process.hpp"
#include "core/Processes.hpp"
#include "dap/Debugger.hpp"
#include "core/Sha256.hpp"
#include "project/JdkDownload.hpp"
#include "project/NewProject.hpp"
#include "core/Zip.hpp"
#include "ext/Packs.hpp"
#include "ext/WasmHost.hpp"
#include "syntax/WasmGrammars.hpp"
#include "CodeCompletion.hpp"
#include "Refactoring.hpp"

#include "ui/EditorElement.hpp"
#include "core/Process.hpp"
#include "terminal/TerminalSession.hpp"
#include "vcs/Git.hpp"
#include "ui/TerminalElement.hpp"

#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>
#include <tmui/components/Snackbar.hpp>

#include <tmui/tmui.hpp>

#include <codeman/Version.hpp>
#include <lunasvg.h>

#include <RmlUi/Core.h>
#include <RmlUi/Debugger.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

TMUI_DECLARE_RESOURCES(codeman)

// packaging/codeman.svg, built in (cmake/Packaging.cmake)
extern "C" const char cm_text_app_icon[];

namespace fs = std::filesystem;

namespace {

struct Options {
    std::string folder;
    std::string dataDir;
    std::string screenshot;
    bool selftest = false;
    bool bench = false;
    std::size_t benchLines = 1'000'000;
    std::string selftestDir;
    bool light = false;
    bool version = false;
    std::string benchJson;
};

Options parseArgs(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (arg == "--data-dir")
            options.dataDir = next();
        else if (arg == "--screenshot")
            options.screenshot = next();
        else if (arg == "--bench") {
            options.bench = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
                options.benchLines = std::stoul(next());
        } else if (arg == "--light")
            options.light = true;
        else if (arg == "--version")
            options.version = true;
        else if (arg == "--bench-json")
            options.benchJson = next();
        else if (arg == "--selftest") {
            options.selftest = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
                options.selftestDir = next();
        } else if (!arg.empty() && arg[0] != '-')
            options.folder = arg;
    }
    return options;
}

/** The window's icon, drawn from the app's SVG: what the taskbar and the window switcher show on Linux and Windows */
void setWindowIcon(SDL_Window* window)
{
    std::unique_ptr<lunasvg::Document> svg = lunasvg::Document::loadFromData(cm_text_app_icon);
    if (!svg)
        return;
    lunasvg::Bitmap bitmap = svg->renderToBitmap(256, 256);
    if (bitmap.isNull())
        return;
    bitmap.convertToRGBA();
    if (SDL_Surface* surface = SDL_CreateSurfaceFrom(bitmap.width(), bitmap.height(), SDL_PIXELFORMAT_RGBA32, bitmap.data(), bitmap.stride())) {
        SDL_SetWindowIcon(window, surface);
        SDL_DestroySurface(surface);
    }
}

fs::path userDataDir()
{
    char* path = SDL_GetPrefPath("CodeMan", "CodeMan");
    fs::path dir = path ? fs::path(path) : fs::current_path() / ".codeman-data";
    SDL_free(path);
    return dir;
}

void writeFile(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// --- Self-test ---

class SelfTest {
public:
    SelfTest(tmui::App& app, Rml::ElementDocument* document, cm::Workbench& workbench, fs::path project, std::string dir)
        : app_(app), document_(document), bench_(workbench), project_(std::move(project)), dir_(std::move(dir))
    {
    }

    int run()
    {
        using cm::EditorTab;
        // Nothing real is downloaded on its own here: the checks that download say when
        bench_.settings().set("tools.download", "ask");
        frames(3);
        snap("welcome.png");
        check("Starts on the welcome screen", visible("welcome") && !visible("workspace"));

        // Every command's icon is there: menus and Find Action show them, and a missing one is an RmlUi warning
        {
            std::string missing;
            for (const cm::Command& command : bench_.commands().all()) {
                if (command.icon.empty())
                    continue;
                const bool path = command.icon.find('/') != std::string::npos || command.icon.find('.') != std::string::npos;
                if (!tmui::Resources::exists(path ? command.icon : "tm://icons/" + command.icon + ".svg"))
                    missing += " " + command.id + " (" + command.icon + ")";
            }
            if (!missing.empty())
                std::printf("missing icons:%s\n", missing.c_str());
            check("Every command's icon exists", missing.empty());
        }

        // Phase 9: Help > About says which version this is
        {
            // A shown dialog with [text] in it, and its button labelled [label]; null if there's none
            auto shownDialog = [&](const std::string& text, const std::string& label, Rml::Element** button) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    // A closed dialog's document lingers, hidden, until it's unloaded
                    Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                    if (!doc->IsVisible())
                        continue;
                    Rml::ElementList dialogs;
                    doc->QuerySelectorAll(dialogs, ".tm-dialog");
                    for (Rml::Element* dialog : dialogs) {
                        if (!dialog->IsVisible() || dialog->GetInnerRML().find(text) == std::string::npos)
                            continue;
                        Rml::ElementList buttons;
                        dialog->QuerySelectorAll(buttons, "tm-button");
                        for (Rml::Element* b : buttons)
                            if (b->GetInnerRML().find(label) != std::string::npos)
                                *button = b;
                        return dialog;
                    }
                }
                return nullptr;
            };
            // The About dialog's text and its OK button, while it's shown
            auto about = [&](Rml::Element** ok) {
                Rml::Element* dialog = shownDialog("An IDE for C, C++, Java and Kotlin", "OK", ok);
                return dialog ? dialog->GetInnerRML() : std::string();
            };
            bench_.commands().run("help.about");
            Rml::Element* ok = nullptr;
            waitFor([&] { return !about(&ok).empty(); }, 3000);
            waitFor([] { return false; }, 800); // its opening animation, which runs on the clock
            snap("about.png");
            check("About shows CodeMan's version", about(&ok).find(std::string("Version ") + cm::kVersion) != std::string::npos && ok);
            click(ok);
            Rml::Element* ignored = nullptr;
            check("OK closes it", waitFor([&] { return about(&ignored).empty(); }, 3000));
            waitFor([] { return false; }, 800);

            // Settings: its Done button closes it (its actions once did nothing, like About's OK)
            Rml::Element* done = nullptr;
            const char* const note = "The size takes effect";
            bench_.commands().run("app.settings");
            waitFor([&] { return shownDialog(note, "Done", &done) != nullptr; }, 3000);
            waitFor([] { return false; }, 800);
            check("Settings opens, with a Done button", shownDialog(note, "Done", &done) && done);

            // Its Keymap page: click a command, press keys, and the shortcut is the user's
            if (Rml::Element* dialog = shownDialog(note, "Done", &done)) {
                Rml::Element* sections = dialog->QuerySelector(".cm-settings-sections > *");
                if (sections) {
                    Rml::Dictionary parameters;
                    parameters["value"] = "keymap";
                    tmui::Segmented(sections).setValue("keymap"); // as a click would
                    sections->DispatchEvent("change", parameters);
                }
                frames(3);
                Rml::Element* row = dialog->QuerySelector("[data-command=\"edit.duplicate\"]");
                if (row) {
                    row->ScrollIntoView(false);
                    frames(2);
                    click(row);
                    frames(2);
                    withModifier(SDL_KMOD_LALT, [&] { key(SDLK_K); });
                    frames(3);
                }
                const nlohmann::json bound = bench_.settings().userValue("keybindings");
                check("The Keymap page rebinds a command by its pressed keys",
                      row && bound.is_object() && bound.value("edit.duplicate", std::string()) == "Alt+K" &&
                          bench_.keymap().shortcutText("edit.duplicate") == "Alt+K");
                snap("settings-keymap.png");
                bench_.settings().set("keybindings", nlohmann::json::object());
                frames(2);
                check("and its default comes back without the override", bench_.keymap().shortcutText("edit.duplicate") != "Alt+K");
            }
            shownDialog(note, "Done", &done);
            click(done);
            check("Done closes Settings", waitFor([&] { return !shownDialog(note, "Done", &ignored); }, 3000));
            waitFor([] { return false; }, 800);
        }

        // Phase 9, part 2: Check for Updates, against a feed standing in for GitHub's
        {
            const fs::path feed = project_.parent_path() / "latest-release.json";
            auto release = [&](const std::string& version) {
                writeFile(feed, R"({"tag_name": "v)" + version + R"(", "draft": false, "prerelease": false, "html_url": ")" +
                                    cm::LspClient::fileUri((project_.parent_path() / "release.html").string()) + R"("})");
            };
            auto said = [&](const std::string& text) {
                return !bench_.notifications().empty() && bench_.notifications().front().second.find(text) != std::string::npos;
            };
            bench_.setUpdateSource(cm::LspClient::fileUri(feed.string()), true);
            release("99.0.0");
            bench_.commands().run("help.checkForUpdates");
            check("Check for Updates says a newer version is out, and remembers the check",
                  waitFor([&] { return said("CodeMan 99.0.0 is out"); }, 5000) && bench_.availableUpdate() &&
                      bench_.availableUpdate()->version == "99.0.0" &&
                      cm::UpdateState::load(bench_.dataDir() / "updates.json").notified == "99.0.0");
            // On its own, a version already told about isn't said again
            const std::size_t before = bench_.notifications().size();
            bench_.checkForUpdates(false);
            waitFor([&] { return !bench_.checkingForUpdates(); }, 5000);
            check("A check on its own doesn't say the same version twice", bench_.notifications().size() == before);
            release(cm::kVersion);
            bench_.commands().run("help.checkForUpdates");
            check("Check for Updates says when this is the newest",
                  waitFor([&] { return said("is the newest version"); }, 5000) && !bench_.availableUpdate());
            bench_.setUpdateSource(cm::kUpdateUrl, false);
        }

        // Phase 9, part 3: a crash report from last time is shown once, and Don't Send keeps it unsent
        {
            const fs::path crashes = bench_.dataDir() / "crashes";
            writeFile(crashes / "crash-1800000000-42.txt",
                      std::string("CodeMan ") + cm::kVersion + "\nSystem: test\nSignal: SIGSEGV (a bad memory access)\nStack:\n");
            bench_.showCrashReports();
            auto button = [&](const std::string& text) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                    if (!doc->IsVisible() || doc->GetInnerRML().find("CodeMan quit unexpectedly") == std::string::npos)
                        continue;
                    Rml::ElementList buttons;
                    doc->QuerySelectorAll(buttons, ".tm-dialog tm-button");
                    for (Rml::Element* b : buttons)
                        if (b->GetInnerRML().find(text) != std::string::npos)
                            return b;
                }
                return nullptr;
            };
            waitFor([&] { return button("Don't Send") != nullptr; }, 3000);
            waitFor([] { return false; }, 800); // its opening animation
            snap("crash-report.png");
            check("A crash report from last time is offered, to report on GitHub or not",
                  button("Report on GitHub") && button("Open Report") && button("Don't Send"));
            click(button("Don't Send"));
            check("Don't Send closes it and marks the report shown",
                  waitFor([&] { return !button("Don't Send"); }, 3000) && fs::exists(crashes / "crash-1800000000-42.seen.txt") &&
                      cm::unseenCrashReports(crashes).empty());
            waitFor([] { return false; }, 800);
        }

        check("Opens the project", bench_.openProject(project_));
        frames(3);
        check("The workspace replaces the welcome screen", !visible("welcome") && visible("workspace"));
        const auto& rows = bench_.project().tree()->rows();
        check("The tree lists the project without excluded folders", rows.size() == 4 && rows[1]->name == "src");

        // Keyboard in the tree: down to src, open it, down to main.cpp, Enter opens it
        bench_.project().focus();
        frames(1);

        key(SDLK_DOWN);
        key(SDLK_RIGHT);
        key(SDLK_DOWN);
        key(SDLK_DOWN);
        key(SDLK_RETURN);
        frames(3);
        EditorTab* tab = bench_.editors().active();
        check("Arrows and Enter in the tree open a file", tab && tab->path.filename() == "main.cpp");
        if (!tab)
            std::printf("       tree focused: %d, selected: %s, rows: %zu\n", focused("project-tree"),
                        bench_.project().selected().string().c_str(), bench_.project().tree()->rows().size());
        check("The opened file's editor has focus", tab && tab->editor->IsPseudoClassSet("focus"));
        if (!tab)
            return finish();

        text("// edited");
        key(SDLK_RETURN);
        frames(2);
        check("Typing marks the tab changed", tab->dirty());
        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_S); });
        frames(1);
        check("Ctrl+S saves", !tab->dirty() && readFile(project_ / "src/main.cpp").rfind("// edited\n", 0) == 0);
        snap("project.png");

        // Go to File
        waitFor([&] { return !bench_.indexing(); }, 5000);
        withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, [&] { key(SDLK_N); });
        frames(2);
        check("Ctrl+Shift+N opens Go to File", bench_.quickOpen().isOpen() && bench_.quickOpen().title() == "Go to File");
        text("readme");
        frames(2);
        const auto& found = bench_.quickOpen().items();
        check("Go to File finds by fuzzy name", !found.empty() && found[0].text == "README.md");
        snap("goto-file.png");
        key(SDLK_RETURN);
        frames(3);
        tab = bench_.editors().active();
        check("Enter opens the file found", !bench_.quickOpen().isOpen() && tab && tab->path.filename() == "README.md");

        // Find Action
        withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, [&] { key(SDLK_A); });
        frames(2);
        text("split right");
        frames(2);
        check("Find Action finds Split Right",
              !bench_.quickOpen().items().empty() && bench_.quickOpen().items()[0].text == "Split Right");
        key(SDLK_RETURN);
        frames(3);
        check("Split Right makes a second group with the file in it",
              bench_.editors().groupCount() == 2 && bench_.editors().activeGroup() == 1 &&
                  bench_.editors().active()->path.filename() == "README.md");
        snap("split.png");

        // Double Shift
        key(SDLK_LSHIFT);
        key(SDLK_LSHIFT);
        frames(2);
        check("Double Shift opens Search Everywhere",
              bench_.quickOpen().isOpen() && bench_.quickOpen().title() == "Search Everywhere");
        snap("search-everywhere.png");
        key(SDLK_ESCAPE);
        frames(2);
        check("Escape closes it", !bench_.quickOpen().isOpen());

        // Alt+1: to the tree, then hide it
        withModifier(SDL_KMOD_LALT, [&] { key(SDLK_1); });
        frames(1);
        check("Alt+1 focuses the project tree", focused("project-tree"));
        withModifier(SDL_KMOD_LALT, [&] { key(SDLK_1); });
        frames(1);
        check("Alt+1 again hides it and goes back to the editor",
              !bench_.projectVisible() && bench_.editors().active()->editor->IsPseudoClassSet("focus"));

        // The tree by mouse: a folder's arrow opens and closes it, a double click on a folder does too, and a double
        // click on a file opens it. Each first press draws the rows again, which once lost the double click
        {
            bench_.toolWindows().show("project", false);
            frames(3);
            auto row = [&](const std::string& name) -> Rml::Element* {
                Rml::ElementList names;
                document_->GetElementById("project-tree")->GetElementsByClassName(names, "cm-tree-name");
                for (Rml::Element* n : names)
                    if (n->GetInnerRML() == name)
                        return n->GetParentNode();
                return nullptr;
            };
            auto chevron = [&](Rml::Element* r) -> Rml::Element* {
                Rml::ElementList found;
                if (r)
                    r->GetElementsByClassName(found, "cm-tree-chevron");
                return found.empty() ? nullptr : found.front();
            };
            auto doubleClick = [&](Rml::Element* e) {
                if (!e)
                    return;
                const Rml::Vector2f at = centre(e);
                mouseMove(at);
                mouseButton(true);
                mouseButton(false);
                frames(1);
                mouseButton(true);
                mouseButton(false);
                frames(2);
            };
            const cm::FileTree::Node* src = bench_.project().tree()->find(project_ / "src");
            const bool before = src && src->expanded;
            click(chevron(row("src")));
            frames(2);
            const bool toggled = src && src->expanded != before;
            click(chevron(row("src")));
            frames(2);
            check("A folder's arrow opens and closes it", toggled && src->expanded == before);
            waitFor([] { return false; }, 600); // not a double click with the next one
            doubleClick(row("src"));
            check("A double click on a folder opens or closes it", src && src->expanded != before);
            waitFor([] { return false; }, 600);
            // A file no group has open yet, so closing it afterwards leaves the groups as they were
            const bool wasOpen = bench_.editors().find(project_ / "CMakeLists.txt") != nullptr;
            doubleClick(row("CMakeLists.txt"));
            check("A double click on a file opens it", waitFor([&] {
                      cm::EditorTab* t = bench_.editors().active();
                      return t && t->path.filename() == "CMakeLists.txt";
                  }, 3000));
            if (!wasOpen && bench_.editors().active() && bench_.editors().active()->path.filename() == "CMakeLists.txt")
                bench_.commands().run("editor.close");
            if (src && src->expanded != before) {
                waitFor([] { return false; }, 600);
                click(chevron(row("src")));
            }
            bench_.toolWindows().hide("project");
            frames(2);
        }

        // Only the tool windows that apply: this is a CMake project, not a Gradle or Maven one
        check("A CMake project has a CMake button and no Gradle or Maven one",
              bench_.toolWindows().available("cmake") && !bench_.toolWindows().available("javabuild"));

        // Clicking on a name marks its other uses on screen (there's no language server here, so by the word)
        {
            cm::EditorTab* tab = bench_.editors().active();
            if (tab) {
                const std::string before = tab->editor->buffer().text();
                tab->editor->model().apply({{0, before.size(), "int value = 1;\nint other = value + value;\n"}});
                tab->editor->setCaret(6);
                frames(2);
                check("The caret on a name marks each of its uses", tab->editor->shownOccurrences().size() == 3);
                snap("occurrences.png");
                tab->editor->setCaret(10); // on "="
                frames(2);
                check("and nothing when it's on no name", tab->editor->shownOccurrences().empty());
                bench_.settings().set("editor.occurrences.enabled", false);
                tab->editor->setCaret(6);
                frames(2);
                check("Turned off, nothing is marked", tab->editor->shownOccurrences().empty());
                bench_.settings().set("editor.occurrences.enabled", true);
                tab->editor->model().apply({{0, tab->editor->buffer().length(), before}});
                bench_.commands().run("file.save");
                frames(1);
            }
        }

        // Menus: the item under the pointer is highlighted, another title opens its menu on hover, and Open Recent
        // opens beside its item
        {
            bench_.settings().set("workbench.mainMenu", "menuBar");
            frames(2);
            auto title = [&](const std::string& menu) {
                return document_->QuerySelector("#menus [data-menu=\"" + menu + "\"]");
            };
            auto openMenus = [&] {
                int open = 0;
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                    if (doc->IsVisible() && doc->QuerySelector(".tm-menu"))
                        ++open;
                }
                return open;
            };
            auto menuItem = [&](const std::string& text) -> Rml::Element* {
                for (int d = app_.context()->GetNumDocuments() - 1; d >= 0; --d) {
                    Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                    if (!doc->IsVisible())
                        continue;
                    Rml::ElementList items;
                    doc->QuerySelectorAll(items, ".tm-menu-item");
                    for (Rml::Element* item : items)
                        if (item->GetInnerRML().find(text) != std::string::npos)
                            return item;
                }
                return nullptr;
            };
            Rml::Element* file = title("file");
            Rml::Element* edit = title("edit");
            if (file && edit) {
                mouseMove(centre(file));
                mouseButton(true);
                mouseButton(false);
                frames(3);
                Rml::Element* save = menuItem("Save All");
                if (save) {
                    mouseMove(centre(save));
                    frames(2);
                }
                waitFor([] { return false; }, 250); // the tint fades in
                // It's drawn in a color: the item's own background. (A tint inside it once had full opacity and no
                // height, so nothing showed, and a check of :hover alone passed)
                auto lit = [](Rml::Element* item) {
                    return item && item->GetComputedValues().background_color().alpha > 0 &&
                           item->GetBox().GetSize(Rml::BoxArea::Border).y > 0.f;
                };
                check("The menu item under the pointer is highlighted", save && save->IsPseudoClassSet("hover") && lit(save) &&
                          !lit(menuItem("Exit")));
                snap("menu-hover.png");
                mouseMove(centre(edit));
                frames(3);
                check("Moving onto another menu's title opens that menu instead",
                      openMenus() == 1 && edit->IsClassSet("cm-open") && !file->IsClassSet("cm-open") && menuItem("Undo"));
                mouseMove(centre(file));
                frames(3);
                Rml::Element* recent = menuItem("Open Recent");
                if (recent) {
                    mouseMove(centre(recent));
                    frames(3);
                }
                check("Open Recent opens beside its item on hover", recent && openMenus() == 2);
                // On to the submenu, through the menu's padding and the gap, and down its items on a slant: it stays
                // open, and the item under the pointer is highlighted
                Rml::Element* first = nullptr;
                for (int d = app_.context()->GetNumDocuments() - 1; d >= 0 && !first; --d)
                    if (Rml::ElementDocument* doc = app_.context()->GetDocument(d); doc->IsVisible() && doc->QuerySelector(".tm-menu"))
                        first = doc->QuerySelector(".tm-menu-item");
                bool stayed = first != nullptr;
                if (first && recent) {
                    const Rml::Vector2f from = centre(recent), to = centre(first);
                    for (int step = 1; step <= 12; ++step) {
                        const float t = float(step) / 12.f;
                        mouseMove({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t + 10.f * t});
                        frames(1);
                        stayed = stayed && openMenus() == 2;
                    }
                    waitFor([] { return false; }, 250);
                }
                check("Moving onto the submenu keeps it open, and its item under the pointer is highlighted",
                      stayed && first && first->IsPseudoClassSet("hover") && lit(first));
                snap("menu-submenu.png");
                // Back onto another of File's items, straight down from Open Recent: the submenu closes
                if (recent) {
                    mouseMove(centre(recent));
                    frames(2);
                    if (Rml::Element* below = menuItem("New File"))
                        for (int step = 1; step <= 4; ++step) {
                            const Rml::Vector2f a = centre(recent), b = centre(below);
                            mouseMove({a.x, a.y + (b.y - a.y) * float(step) / 4.f});
                            frames(1);
                        }
                    frames(2);
                }
                check("Moving onto another item of the menu closes the submenu", openMenus() == 1);
                // One press outside both closes both
                if (recent) {
                    mouseMove(centre(recent));
                    frames(1);
                    mouseMove(centre(recent) + Rml::Vector2f(4.f, 0.f));
                    frames(3);
                }
                const bool reopened = openMenus() == 2;
                mouseMove(centre(document_->GetElementById("status-caret")) - Rml::Vector2f(0.f, 300.f));
                mouseButton(true);
                mouseButton(false);
                frames(3);
                check("One press outside a menu and its submenu closes both", reopened && openMenus() == 0);
                if (openMenus() == 0) {
                    // Back to File's menu, for the checks after
                    mouseMove(centre(file));
                    mouseButton(true);
                    mouseButton(false);
                    frames(3);
                }
                for (int i = 0; i < 2 && openMenus() > 0; ++i) {
                    key(SDLK_ESCAPE);
                    frames(2);
                }
                check("Escape closes them", openMenus() == 0);
            } else {
                check("The menu bar has File and Edit", false);
            }
            bench_.settings().set("workbench.mainMenu", "auto");
            frames(2);
        }

        // Tabs: dragging one along the strip puts it in a new place
        {
            const bool wasOpen = bench_.editors().find(project_ / "CMakeLists.txt") != nullptr;
            bench_.editors().open(project_ / "CMakeLists.txt");
            frames(3);
            const int group = bench_.editors().activeGroup();
            const std::vector<cm::EditorTab*> before = bench_.editors().tabs(group);
            bool moved = false;
            if (before.size() >= 2) {
                const Rml::Vector2f from = centre(before.front()->tab), to = centre(before.back()->tab);
                mouseMove(from);
                mouseButton(true);
                for (int step = 1; step <= 10; ++step)
                    mouseMove({from.x + (to.x - from.x + 30.f) * float(step) / 10.f, from.y});
                mouseButton(false);
                frames(2);
                const std::vector<cm::EditorTab*> after = bench_.editors().tabs(group);
                moved = after.size() == before.size() && after.back() == before.front() && after.front() == before[1] &&
                        bench_.editors().active() == before.front() &&
                        after.back()->tab->GetParentNode()->GetLastChild() == after.back()->tab;
                bench_.editors().moveTab(group, int(after.size()) - 1, 0);
                frames(2);
            }
            check("Dragging a tab along the strip moves it there", moved && bench_.editors().tabs(group) == before);
            int g = -1, i = -1;
            if (!wasOpen && bench_.editors().find(project_ / "CMakeLists.txt", &g, &i) && g >= 0)
                bench_.editors().close(g, i);
            frames(2);
        }

        // Changes made outside CodeMan
        writeFile(project_ / "src/added.cpp", "// new\n");
        writeFile(project_ / "src/main.cpp", "int main() { return 1; }\n");
        const bool sawFile = waitFor([&] { return bench_.project().tree()->find(project_ / "src/added.cpp") != nullptr; }, 8000);
        waitFor([&] {
            cm::EditorTab* t = bench_.editors().find(project_ / "src/main.cpp");
            return t && t->editor->buffer().text() == "int main() { return 1; }\n";
        }, 3000);
        check("A file made outside shows in the tree", sawFile);
        waitFor([&] { return !bench_.indexing(); }, 5000);
        const auto& files = bench_.index().files();
        check("and in Go to File", std::find(files.begin(), files.end(), "src/added.cpp") != files.end());
        EditorTab* mainTab = bench_.editors().find(project_ / "src/main.cpp");
        check("An open file changed outside reloads",
              mainTab && mainTab->editor->buffer().text() == "int main() { return 1; }\n");

        // Session: close and open again
        bench_.editors().active()->editor->setCaret(3);
        bench_.closeProject();
        frames(2);
        check("Closing the project goes back to the welcome screen", visible("welcome"));
        snap("welcome-recent.png");
        bench_.openProject(project_);
        frames(3);
        if (bench_.editors().groupCount() != 2 || bench_.editors().tabs(0).size() != 1 ||
            bench_.editors().tabs(bench_.editors().groupCount() - 1).size() != 1)
            for (int g = 0; g < bench_.editors().groupCount(); ++g)
                for (const auto& t : bench_.editors().tabs(g))
                    std::printf("       group %d: %s\n", g, t->path.filename().string().c_str());
        check("Reopening restores both groups and their files",
              bench_.editors().groupCount() == 2 && bench_.editors().tabs(0).size() == 1 &&
                  bench_.editors().tabs(1).size() == 1);
        check("and which file was active, and where the caret was",
              bench_.editors().active() && bench_.editors().active()->path.filename() == "README.md" &&
                  bench_.editors().active()->editor->caret() == 3);
        check("and the hidden project tree", !bench_.projectVisible());

        // Phase 2: editing commands, find, find in files
        if (EditorTab* t = bench_.editors().active()) {
            const std::size_t lines = t->editor->buffer().lineCount();
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_D); });
            frames(1);
            check("Ctrl+D duplicates the line", t->editor->buffer().lineCount() == lines + 1);
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
            frames(1);
            check("Ctrl+Z undoes it", t->editor->buffer().lineCount() == lines);

            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_F); });
            frames(2);
            cm::FindBar& find = bench_.editors().findBar();
            check("Ctrl+F opens the find bar", find.visible());
            find.setQuery({.pattern = "e"});
            frames(1);
            check("and it counts matches", !find.summary().empty() && find.summary() != "No results");
            snap("find.png");
            key(SDLK_ESCAPE);
            frames(1);
            check("Escape closes it", !find.visible());
        }
        bench_.findInFiles().open(project_, "main", false);
        frames(1);
        waitFor([&] { return !bench_.findInFiles().searching(); }, 5000);
        frames(1);
        check("Find in Files finds matches", bench_.findInFiles().matchCount() > 0);
        snap("find-in-files.png");
        bench_.findInFiles().openInToolWindow();
        frames(2);
        check("and keeps them in the Find window", visible("bottom-panel") && bench_.findInFiles().toolRows() > 0);
        withModifier(SDL_KMOD_LALT, [&] { key(SDLK_3); });
        frames(1);
        check("Alt+3 hides the Find window", !visible("bottom-panel"));

        // Closing a changed tab saves it
        bench_.editors().focusActive();
        text("Z");
        frames(1);
        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_F4); });
        frames(2);
        check("Ctrl+F4 closes the tab and saves it", readFile(project_ / "README.md").substr(0, 4) == "# HZ" ||
                                                        readFile(project_ / "README.md").find('Z') != std::string::npos);
        check("Closing a group's last tab removes the group", bench_.editors().groupCount() == 1);

        // Phase 2.5: the tool-window bars, tooltips, moving windows, the layout across a restart
        cm::ToolWindows& tools = bench_.toolWindows();
        check("Project, Find and Notifications have buttons on the bars",
              parentId(stripeButton("project")) == "stripe-left-top" && parentId(stripeButton("find")) == "stripe-left-bottom" &&
                  parentId(stripeButton("notifications")) == "stripe-right-top");
        click(stripeButton("notifications"));
        frames(2);
        check("Clicking a bar button opens its window", tools.visible("notifications") && visible("right-panel") &&
                                                            stripeButton("notifications")->IsClassSet("cm-selected"));
        click(stripeButton("notifications"));
        frames(2);
        check("and clicking it again hides it", !tools.visible("notifications") && !visible("right-panel"));
        mouseMove(centre(stripeButton("project")));
        Rml::Element* tooltip = document_->QuerySelector(".cm-tooltip");
        waitFor([&] { return !tooltip->IsClassSet("cm-hidden"); }, 2000);
        check("Hovering a button shows its name and shortcut",
              !tooltip->IsClassSet("cm-hidden") && tooltip->GetInnerRML() == "Project   Alt+1");
        drag(stripeButton("find"), centre(document_->GetElementById("stripe-right-top")));
        frames(3);
        check("Dragging a button to the other bar moves its window",
              tools.dock("find") == cm::Dock::Right && parentId(stripeButton("find")) == "stripe-right-top");
        check("and the drag didn't count as a click", !tools.visible("find"));
        withModifier(SDL_KMOD_LALT, [&] { key(SDLK_3); });
        frames(2);
        check("Alt+3 opens Find in its new place", tools.visible("find") && visible("right-panel") && !visible("bottom-panel"));
        tools.moveTo("notifications", cm::Dock::Bottom);
        tools.show("notifications", false);
        tools.show("project", false);
        tools.setSize(cm::Dock::Left, 333.f);
        frames(2);
        check("Move to puts a window in another panel", visible("bottom-panel") && parentId(stripeButton("notifications")) == "stripe-left-bottom");
        snap("islands.png");
        bench_.closeProject();
        frames(2);
        bench_.openProject(project_);
        frames(3);
        check("The layout survives closing and reopening the project",
              tools.dock("find") == cm::Dock::Right && tools.dock("notifications") == cm::Dock::Bottom &&
                  tools.visible("project") && tools.visible("notifications") && int(tools.size(cm::Dock::Left)) == 333);
        tools.spec("project")->setView("Open Files");
        frames(2);
        Rml::Element* openFiles = document_->GetElementById("open-files");
        check("The Project window's Open Files view lists the open files",
              visible("open-files") && !visible("project-tree") && openFiles->GetNumChildren() == int(bench_.editors().tabs(0).size()));
        tools.spec("project")->setView("Project");
        frames(1);
        click(document_->GetElementById("main-menu-button"));
        frames(2);
        snap("main-menu.png");
        {
            // It opens under the pointer; its first item's submenu waits for the pointer to move (it once opened at
            // once, and Escape left the ☰ menu open, taking the keys of every check after)
            int menus = 0;
            for (int d = 0; d < app_.context()->GetNumDocuments(); ++d)
                if (app_.context()->GetDocument(d)->IsVisible() && app_.context()->GetDocument(d)->QuerySelector(".tm-menu"))
                    ++menus;
            check("The ☰ button opens its menu, and no submenu by itself", menus == 1);
        }
        key(SDLK_ESCAPE);
        frames(1);
        bench_.settings().set("workbench.compact", true);
        frames(2);
        check("workbench.compact turns the gaps and corners off", document_->IsClassSet("cm-compact"));
        snap("compact.png");
        bench_.settings().set("workbench.compact", false);
        frames(1);

        // Phase 3: language packs, folding and the Structure window
        writeFile(project_ / "src/shapes.cpp", "#include <vector>\n"                // 0
                                               "namespace shapes {\n"              // 1
                                               "struct Point {\n"                  // 2
                                               "    int x = 0;\n"                  // 3
                                               "    int y = 0;\n"                  // 4
                                               "};\n"                              // 5
                                               "double area(const Point& p)\n"     // 6
                                               "{\n"                               // 7
                                               "    double a = p.x;\n"             // 8
                                               "    a *= p.y;\n"                   // 9
                                               "    return a;\n"                   // 10
                                               "}\n"                               // 11
                                               "} // namespace shapes\n");         // 12
        bench_.openAt(project_ / "src/shapes.cpp", 0, 0);
        frames(2);
        tab = bench_.editors().active();
        cm::EditorElement* shapes = tab ? tab->editor : nullptr;
        const bool parsed = shapes && waitFor([&] { return !shapes->foldRegions().empty(); }, 3000);
        check("A C++ file gets fold regions from the cpp pack", parsed && tab->language == "C++");
        if (shapes) {
            const std::size_t before = shapes->rowCount();
            shapes->setCaret(tab->editor->buffer().lineStart(9));
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_MINUS); });
            frames(1);
            check("Ctrl+- collapses the block around the caret",
                  shapes->collapsedFolds().size() == 1 && shapes->collapsedFolds()[0] == cm::FoldRange{7, 11} &&
                      shapes->rowCount() == before - 3 && shapes->caretLine() == 7);
            snap("folded.png");
            text("x");
            frames(1);
            check("Typing on a collapsed region's first line keeps it collapsed", shapes->collapsedFolds().size() == 1);
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_EQUALS); });
            frames(1);
            check("Ctrl+= expands it", shapes->collapsedFolds().empty() && shapes->rowCount() == before);
            withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, [&] { key(SDLK_MINUS); });
            frames(1);
            check("Collapse All folds every region", shapes->collapsedFolds().size() == shapes->foldRegions().size() &&
                                                         shapes->rowCount() < before);
            shapes->setCaret(tab->editor->buffer().lineStart(4));
            frames(1);
            check("Moving the caret into a collapsed region opens it", !shapes->lineHidden(4));
            shapes->expandAll();
            frames(1);
        }

        // Structure: Alt+7
        withModifier(SDL_KMOD_LALT, [&] { key(SDLK_7); });
        frames(2);
        cm::StructureView& structure = bench_.structure();
        std::string outline;
        for (const cm::OutlineItem& item : structure.items())
            outline += item.name + "/" + std::to_string(item.depth) + " ";
        check("Alt+7 shows the file's structure", tools.visible("structure") && visible("left-panel") &&
                                                      outline == "shapes/0 Point/1 x/2 y/2 area/1 ");
        if (outline != "shapes/0 Point/1 x/2 y/2 area/1 ")
            std::printf("       outline: %s\n", outline.c_str());
        Rml::Element* list = document_->GetElementById("structure");
        if (list && list->GetNumChildren() >= 5 && shapes) {
            click(list->GetChild(4)); // area
            frames(2);
            check("Clicking an item goes to it", shapes->caretLine() == 6 && structure.selected() == 4);
            shapes->setCaret(tab->editor->buffer().lineStart(3) + 6);
            frames(2);
            check("The item at the caret is selected", structure.selected() == 2);
        } else {
            check("Clicking an item goes to it", false);
            check("The item at the caret is selected", false);
        }
        snap("structure.png");

        // CMake
        writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.25)\nproject(demo CXX)\n"
                                               "add_executable(demo src/main.cpp)\n");
        bench_.openAt(project_ / "CMakeLists.txt", 0, 0);
        frames(2);
        tab = bench_.editors().active();
        waitFor([&] { return structure.itemCount() == 2; }, 3000);
        check("CMakeLists.txt is CMake, with its targets in Structure",
              tab && tab->language == "CMake" && tab->editor->syntax() && structure.itemCount() == 2);

        // Zig, a language CodeMan doesn't know: the SDK's sample pack, its grammar in WebAssembly
        if (cm::wasmGrammarsSupported()) {
            writeFile(project_ / "src/main.zig", "const std = @import(\"std\");\n"
                                                 "const Pair = struct {\n"
                                                 "    x: i32,\n"
                                                 "};\n"
                                                 "pub fn main() void {\n"
                                                 "    std.debug.print(\"hi\\n\", .{});\n"
                                                 "}\n");
            bench_.openAt(project_ / "src/main.zig", 0, 0);
            frames(2);
            tab = bench_.editors().active();
            waitFor([&] { return structure.itemCount() == 3; }, 5000);
            std::string first;
            if (tab && tab->editor->syntax()) {
                const cm::Syntax& syntax = *tab->editor->syntax();
                for (const cm::HighlightSpan& span : syntax.highlights(tab->editor->buffer(), 0, 5))
                    if (span.start == 0)
                        first = syntax.kinds()[span.kind];
            }
            check("A .zig file is Zig, from the SDK's sample pack: highlighted, with its Structure, by a Wasm grammar",
                  tab && tab->language == "Zig" && first == "keyword" && structure.itemCount() == 3);
            if (first != "keyword")
                std::printf("       language: %s, first: %s, items: %zu\n", tab ? tab->language.c_str() : "-",
                            first.c_str(), structure.itemCount());
            snap("zig.png");
        }
        tools.hide("structure");
        frames(1);

        // Indentation from the cmake pack's indents query
        if (tab && tab->language == "CMake" && tab->editor->syntax()) {
            cm::EditorElement* e = tab->editor;
            auto settle = [&] { return waitFor([&] { return e->syntax()->hasTree() && !e->syntax()->parsing(); }, 3000); };
            e->setCaret(e->buffer().length());
            e->focusEditor();
            text("if(WIN32)");
            key(SDLK_RETURN);
            text("endif()");
            const std::size_t ifLine = e->caretLine() - 1;
            e->setCaret(e->buffer().lineEnd(ifLine));
            settle();
            key(SDLK_RETURN);
            text("message(hi)");
            check("Enter inside an if() block goes one level in", e->buffer().lineText(ifLine + 1) == "    message(hi)");
            // Reformat Code without a language server fixes the indentation
            e->run([&](cm::EditModel& m) { m.apply({{m.buffer().lineStart(ifLine + 1), m.buffer().lineStart(ifLine + 1) + 4, ""}}); });
            settle();
            withModifier(SDL_Keymod(SDL_KMOD_LCTRL | SDL_KMOD_LALT), [&] { key(SDLK_L); });
            check("Ctrl+Alt+L indents a CMake file", e->buffer().lineText(ifLine + 1) == "    message(hi)");
            for (int i = 0; i < 20 && tab->dirty(); ++i)
                withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
            check("Undo takes it all back", !tab->dirty());
        }

        // Phase 3: clangd, when it's installed
        const cm::LanguageServerDef* clangd = cm::packRegistry().server("clangd");
        if (!clangd || cm::findServerProgram(*clangd).empty()) {
            std::printf("[skip] clangd isn't installed, so the language server checks didn't run\n");
        } else {
            const fs::path demo = project_ / "src/lsp_demo.cpp";
            writeFile(demo, "struct Point { int x; };\n"      // 0
                            "int area(const Point& p)\n"      // 1
                            "{\n"                             // 2
                            "    return p.x;\n"               // 3
                            "}\n"                             // 4
                            "int main()\n"                    // 5
                            "{\n"                             // 6
                            "    Point p{2};\n"               // 7
                            "    int a = area(p);\n"          // 8
                            "    return a + missing;\n"       // 9
                            "}\n");
            bench_.openAt(demo, 0, 0);
            frames(2);
            cm::EditorTab* lspTab = bench_.editors().find(demo);
            auto& servers = bench_.languageServers();
            const bool reported = waitFor([&] { return servers.diagnostics().count(demo) != 0; }, 30000);
            const std::string firstMessage = reported ? servers.diagnostics().at(demo)[0].message : "";
            check("clangd reports an error, in the editor and in Problems",
                  reported && firstMessage.find("missing") != std::string::npos && lspTab &&
                      !lspTab->editor->diagnostics().empty() && bench_.problems().errors() >= 1);
            if (!reported)
                std::printf("       servers: %zu, first: %s\n", servers.statuses().size(),
                            servers.statuses().empty() ? "" : servers.statuses()[0].detail.c_str());
            tools.show("problems", false);
            frames(2);
            snap("problems.png");
            if (lspTab) {
                const std::string source = lspTab->editor->buffer().text();
                lspTab->editor->setCaret(source.find("area(p)") + 1);
                lspTab->editor->focusEditor();
                frames(1);
                withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Q); });
                waitFor([&] { return bench_.insight().hoverVisible(); }, 15000);
                check("Ctrl+Q shows clangd's documentation for the name at the caret",
                      bench_.insight().hoverVisible() && bench_.insight().hoverText().find("area") != std::string::npos);
                snap("hover.png");
                withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_B); });
                check("Ctrl+B goes to the definition", waitFor([&] { return lspTab->editor->caretLine() == 1; }, 15000) &&
                                                           !bench_.insight().hoverVisible());
                withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LALT, [&] { key(SDLK_LEFT); });
                frames(1);
                check("Ctrl+Alt+Left comes back", lspTab->editor->caretLine() == 8);

                // Fixing the error, as typed: the edit goes over as an incremental change
                const std::size_t at = lspTab->editor->buffer().text().find("missing");
                lspTab->editor->select(at, at + 7);
                text("0");
                check("Fixing it clears the error", waitFor([&] { return servers.diagnostics().count(demo) == 0; }, 30000) &&
                                                       lspTab->editor->diagnostics().empty() && bench_.problems().errors() == 0);
                // Restarting brings it back up, with the file open again
                bench_.commands().run("lsp.restart");
                frames(1);
                const bool back = waitFor([&] {
                    for (const auto& st : servers.statuses())
                        if (st.state == cm::LanguageServers::State::Ready && st.openFiles >= 1)
                            return true;
                    return false;
                }, 30000);
                check("Restart Language Server starts clangd again", back);

                // Completion: typing a name pops it up; Enter inserts the call, with its parameter selected
                cm::CodeCompletion& completion = bench_.completion();
                cm::EditorElement* ed = lspTab->editor;
                ed->setCaret(ed->buffer().lineEnd(8));
                ed->focusEditor();
                frames(1);
                key(SDLK_RETURN);
                text("ar");
                const bool popped = waitFor([&] { return completion.visible() && !completion.shownLabels().empty(); }, 20000);
                const auto labels = completion.shownLabels();
                check("Typing a name pops up clangd's completions", popped && labels[0].rfind("area", 0) == 0);
                if (!labels.empty())
                    std::printf("       first: %s (%zu shown)\n", labels[0].c_str(), labels.size());
                snap("completion.png");
                key(SDLK_RETURN);
                frames(1);
                auto lineOf = [&](std::size_t line) { return ed->buffer().lineText(line); };
                auto selected = [&] {
                    const cm::Selection& s = ed->model().primary();
                    return ed->buffer().text(s.from(), s.to() - s.from());
                };
                check("Enter inserts the call, with its parameter selected",
                      !completion.visible() && lineOf(9) == "    area(const Point &p)" && selected() == "const Point &p");
                if (lineOf(9) != "    area(const Point &p)")
                    std::printf("       line: '%s', selected '%s'\n", lineOf(9).c_str(), selected().c_str());
                const bool info = waitFor([&] { return completion.signatureVisible(); }, 15000);
                check("Parameter info shows the call's signature, with the parameter marked",
                      info && completion.signatureText().find("[const Point &p]") != std::string::npos);
                if (info)
                    std::printf("       signature: %s\n", completion.signatureText().c_str());
                snap("parameter-info.png");
                text("p");
                key(SDLK_TAB);
                text(";");
                frames(1);
                check("Typing over the parameter and pressing Tab leaves the call", lineOf(9) == "    area(p);");
                if (lineOf(9) != "    area(p);")
                    std::printf("       line: '%s'\n", lineOf(9).c_str());
                // After "." the members
                key(SDLK_RETURN);
                text("p.");
                const bool members = waitFor([&] { return completion.visible(); }, 20000);
                const auto memberLabels = completion.shownLabels();
                check("After \".\" it offers the members", members && !memberLabels.empty() && memberLabels[0] == "x");
                key(SDLK_ESCAPE);
                frames(1);
                check("Escape closes it", !completion.visible());
                text("x;");
                frames(1);
                check("Parameter info closes outside the call", waitFor([&] { return !completion.signatureVisible(); }, 5000));

                // Find Usages: Alt+F7 on the function's name
                cm::Refactoring& refactor = bench_.refactoring();
                auto now = [&] { return ed->buffer().text(); };
                auto count = [&](const std::string& needle) {
                    std::size_t n = 0;
                    const std::string all = now();
                    for (std::size_t at = all.find(needle); at != std::string::npos; at = all.find(needle, at + 1))
                        ++n;
                    return n;
                };
                ed->setCaret(now().find("area(const") + 1);
                frames(1);
                withModifier(SDL_KMOD_LALT, [&] { key(SDLK_F7); });
                const bool usages = waitFor([&] { return !refactor.busy() && bench_.findInFiles().toolRows() > 0; }, 15000);
                // The file's row, then the definition and two calls
                check("Alt+F7 lists the usages in the Find window", usages && tools.visible("find") &&
                                                                       bench_.findInFiles().toolRows() == 4);
                if (usages)
                    std::printf("       rows: %zu\n", bench_.findInFiles().toolRows());
                snap("usages.png");
                tools.hide("find");

                // Rename: everywhere, as one undo step
                refactor.renameTo(*lspTab, now().find("area(const") + 1, "surface");
                check("Rename changes the definition and every call",
                      waitFor([&] { return !refactor.busy() && count("surface") == 3; }, 15000) && count("area") == 0);
                ed->focusEditor();
                withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
                frames(1);
                check("One Ctrl+Z undoes the rename", count("area") == 3 && count("surface") == 0);

                // A quick fix from clangd: removing shapes.cpp's unused #include
                const fs::path shapesFile = project_ / "src/shapes.cpp";
                bench_.openAt(shapesFile, 0, 0);
                frames(2);
                cm::EditorTab* shapesTab = bench_.editors().find(shapesFile);
                const bool unused = waitFor([&] {
                    const auto& all = servers.diagnostics();
                    const auto it = all.find(shapesFile);
                    return it != all.end() && !it->second.empty();
                }, 30000);
                std::vector<cm::CodeAction> actions;
                bool answered = false;
                if (shapesTab) {
                    shapesTab->editor->setCaret(3);
                    refactor.requestActions(*shapesTab, [&](std::vector<cm::CodeAction> list) {
                        actions = std::move(list);
                        answered = true;
                    });
                }
                waitFor([&] { return answered; }, 15000);
                const bool fixOffered = !actions.empty() && actions[0].kind == "quickfix";
                check("Alt+Enter offers clangd's fix for the problem on the line first", unused && fixOffered);
                if (!actions.empty())
                    std::printf("       first action: %s (%s)\n", actions[0].title.c_str(), actions[0].kind.c_str());
                const std::string firstLine = shapesTab ? shapesTab->editor->buffer().lineText(0) : "";
                bench_.commands().run("code.showActions");
                waitFor([&] { return !refactor.busy(); }, 15000);
                frames(2);
                snap("actions.png");
                key(SDLK_ESCAPE);
                frames(1);
                if (fixOffered && shapesTab)
                    refactor.runAction(*shapesTab, actions[0]);
                frames(1);
                check("Choosing it fixes the code", shapesTab && firstLine.find("#include") == 0 &&
                                                        shapesTab->editor->buffer().text().find("#include <vector>") == std::string::npos);
                if (shapesTab) {
                    shapesTab->editor->focusEditor();
                    withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
                }
                bench_.openAt(demo, 0, 0);
                frames(2);
                ed->focusEditor();

                // Reformat Code: clang-format's default style
                ed->setCaret(ed->buffer().length());
                text("int   messy (  ){return 1;}\n");
                withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LALT, [&] { key(SDLK_L); });
                check("Ctrl+Alt+L reformats the file",
                      waitFor([&] { return !refactor.busy() && now().find("int messy() { return 1; }") != std::string::npos; },
                              15000));
                if (now().find("int messy() { return 1; }") == std::string::npos)
                    std::printf("       text:\n%s\n", now().c_str());

                // Switch Header/Source
                writeFile(project_ / "src/lsp_demo.h", "struct Point;\nint area(const Point& p);\n");
                bench_.commands().run("navigate.switchHeaderSource");
                check("Switch Header/Source opens the header",
                      waitFor([&] {
                          const cm::EditorTab* active = bench_.editors().active();
                          return !refactor.busy() && active && active->path.filename() == "lsp_demo.h";
                      }, 15000));
                // A server's edit can't write outside the project unseen
                {
                    const fs::path outside = project_.parent_path() / "codeman-outside.h";
                    writeFile(outside, "int x;\n");
                    const nlohmann::json edit = {
                        {"changes", {{cm::LspClient::fileUri(outside.string()),
                                      nlohmann::json::array({{{"range", {{"start", {{"line", 0}, {"character", 4}}},
                                                                         {"end", {{"line", 0}, {"character", 5}}}}},
                                                              {"newText", "y"}}})}}}};
                    const auto applied = refactor.applyWorkspaceEdit(edit, true);
                    check("Edits to files outside the project are refused", !applied.ok && readFile(outside) == "int x;\n");
                    fs::remove(outside);
                }
                bench_.commands().run("navigate.switchHeaderSource");
                waitFor([&] {
                    const cm::EditorTab* active = bench_.editors().active();
                    return !refactor.busy() && active && active->path == demo;
                }, 15000);

                // Semantic highlighting: clangd says which names are parameters
                const std::size_t param = now().find("&p)") + 1; // clang-format made it "const Point &p"
                auto spanAt = [&](std::size_t offset) -> std::string {
                    for (const auto& span : ed->semanticTokens())
                        if (span.start <= offset && offset < span.end)
                            return ed->semanticKinds()[span.kind];
                    return "";
                };
                check("clangd's semantic tokens mark a parameter as one",
                      waitFor([&] { return spanAt(param) == "variable.parameter"; }, 20000));
                if (spanAt(param) != "variable.parameter")
                    std::printf("       at the parameter: '%s' (%zu spans)\n", spanAt(param).c_str(), ed->semanticTokens().size());

                // Inlay hints: the type auto deduces, drawn after the name, pushing the rest along
                ed->setCaret(ed->buffer().lineEnd(7));
                ed->focusEditor();
                key(SDLK_RETURN);
                text("auto q = area(p);");
                key(SDLK_ESCAPE);
                const std::size_t q = now().find("auto q") + 6;
                auto hintAt = [&](std::size_t offset) -> std::string {
                    for (const auto& h : ed->inlayHints())
                        if (h.offset == offset)
                            return h.label;
                    return "";
                };
                const bool hinted = waitFor([&] { return hintAt(q).find("int") != std::string::npos; }, 20000);
                frames(2);
                const float cell = ed->pointOf(q).x - ed->pointOf(q - 1).x;
                const float gap = ed->pointOf(q + 1).x - ed->pointOf(q).x;
                check("Inlay hints show the type auto deduces, and the text after it moves along",
                      hinted && cell > 0 && gap > cell * 3);
                if (!hinted)
                    std::printf("       %zu hints\n", ed->inlayHints().size());
                snap("inlay-hints.png");
                bench_.settings().set("editor.inlayHints", false);
                frames(2);
                check("Turning editor.inlayHints off takes them away", ed->inlayHints().empty() &&
                                                                          ed->pointOf(q + 1).x - ed->pointOf(q).x == cell);
                bench_.settings().set("editor.inlayHints", true);
                frames(1);

                // Call hierarchy. A caller with a name of its own: clangd takes the two main()s in the project for one
                auto& hierarchy = bench_.hierarchy();
                auto rowNames = [&] {
                    std::string out;
                    for (const auto& row : hierarchy.rows())
                        out += row.name + "/" + std::to_string(row.depth) + " ";
                    return out;
                };
                ed->setCaret(ed->buffer().length());
                ed->focusEditor();
                text("\nint twice() { Point t{3}; return area(t) + area(t); }\n");
                key(SDLK_ESCAPE);
                ed->setCaret(now().find("area(const") + 1);
                frames(1);
                // Callers come from clangd's index, which catches up with the edit: Ctrl+Alt+H until twice is there
                bool callers = false;
                for (int attempt = 0; attempt < 10 && !callers; ++attempt) {
                    withModifier(SDL_Keymod(SDL_KMOD_LCTRL | SDL_KMOD_LALT), [&] { key(SDLK_H); });
                    callers = waitFor([&] { return !hierarchy.busy() && rowNames().find("twice/1") != std::string::npos; }, 2000);
                }
                check("Ctrl+Alt+H shows the function's callers in the Hierarchy window",
                      callers && tools.visible("hierarchy") && hierarchy.modeName() == "Callers" &&
                          rowNames().rfind("area/0 ", 0) == 0 && rowNames().find("main/1") != std::string::npos);
                if (!callers)
                    std::printf("       rows: '%s', status: %s\n", rowNames().c_str(), hierarchy.status().c_str());
                snap("call-hierarchy.png");
                int twiceRow = -1;
                for (std::size_t i = 0; i < hierarchy.rows().size(); ++i)
                    if (hierarchy.rows()[i].name == "twice")
                        twiceRow = int(i);
                hierarchy.activate(twiceRow);
                frames(1);
                check("A caller's row goes to its call", bench_.editors().active() == lspTab &&
                                                             ed->buffer().lineText(ed->caretLine()).find("area(t)") != std::string::npos);

                // Callees: area calls nothing; twice calls area (twice, which is one row). Ctrl+Alt+H keeps the mode
                hierarchy.setMode("Callees");
                const bool none = waitFor([&] { return !hierarchy.busy() && !hierarchy.rows().empty() &&
                                                       hierarchy.rows()[0].expanded; }, 20000);
                check("Callees of a function that calls nothing is just the function", none && rowNames() == "area/0 ");
                ed->setCaret(now().find("int twice") + 5);
                ed->focusEditor();
                frames(1);
                withModifier(SDL_Keymod(SDL_KMOD_LCTRL | SDL_KMOD_LALT), [&] { key(SDLK_H); });
                const bool callees = waitFor([&] { return !hierarchy.busy() && rowNames() == "twice/0 area/1 "; }, 20000);
                check("Callees lists what the function calls", callees && hierarchy.modeName() == "Callees");
                if (!callees)
                    std::printf("       rows: '%s'\n", rowNames().c_str());
                hierarchy.setMode("Callers");

                // Type hierarchy: a struct derived from Point
                ed->setCaret(ed->buffer().length());
                ed->focusEditor();
                text("struct Square : Point { int y; };\n");
                key(SDLK_ESCAPE);
                ed->setCaret(now().find("struct Point") + 8);
                ed->focusEditor();
                frames(1);
                // clangd must have seen the edit: Ctrl+H until Square shows up
                bool subtypes = false;
                for (int attempt = 0; attempt < 10 && !subtypes; ++attempt) {
                    withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_H); });
                    subtypes = waitFor([&] { return !hierarchy.busy() && rowNames() == "Point/0 Square/1 "; }, 2000);
                }
                check("Ctrl+H shows the type's subtypes", subtypes && hierarchy.modeName() == "Subtypes");
                if (!subtypes)
                    std::printf("       rows: '%s', status: %s\n", rowNames().c_str(), hierarchy.status().c_str());
                hierarchy.setMode("Supertypes");
                check("Supertypes of a type with no base shows just the type",
                      waitFor([&] { return !hierarchy.busy() && rowNames() == "Point/0 " && hierarchy.rows()[0].expanded; }, 20000));
                tools.hide("hierarchy");
                frames(1);
            }
            tools.hide("problems");
            frames(1);
        }

#ifndef _WIN32
        // Downloading a language server: a stand-in pack whose server comes as a zip, from a file:// URL
        {
            const fs::path archive = project_.parent_path() / "fakels-1.0.zip";
            cm::writeZip(archive, {{"fakels-1.0/bin/fakels", "#!/bin/sh\nexec cat >/dev/null\n"}});
            const std::string sum = cm::sha256File(archive).value_or("");
            const std::string manifest = R"({ "id": "selftest", "name": "Self-test", "version": "1",
                "languages": [{ "id": "fakelang", "name": "Fake", "extensions": [".fake"] }],
                "languageServers": [{ "id": "fakels", "name": "FakeLS", "languages": ["fakelang"],
                    "command": ["codeman-selftest-fakels"],
                    "download": { "version": "1.0", "program": "fakels-1.0/bin/fakels",
                        "files": { ")" + cm::platformKeys().back() + R"(": { "url": ")" +
                                         cm::LspClient::fileUri(archive.string()) + R"(", "sha256": ")" + sum +
                                         R"(", "size": )" + std::to_string(fs::file_size(archive)) + "}}}}]}";
            cm::packRegistry().addPack(manifest, [](const std::string&) { return std::nullopt; }, "self-test");
            const fs::path fake = project_ / "notes.fake";
            writeFile(fake, "hello\n");
            bench_.openAt(fake, 0, 0);
            frames(2);
            auto& servers = bench_.languageServers();
            auto stateOf = [&] {
                for (const auto& s : servers.statuses())
                    if (s.id == "fakels")
                        return s.state;
                return cm::LanguageServers::State::Stopped;
            };
            check("A missing server with a download is offered", stateOf() == cm::LanguageServers::State::Missing &&
                                                                     servers.downloadable("fakels") == "FakeLS 1.0 (0 MB)" &&
                                                                     bench_.commands().isEnabled("lsp.downloadServer"));
            bench_.commands().run("lsp.downloadServer");
            const bool started = stateOf() == cm::LanguageServers::State::Downloading &&
                                 waitFor([&] { return !servers.downloading("fakels"); }, 15000);
            const fs::path installed = cm::serverInstallRoot() / "fakels/1.0/fakels-1.0/bin/fakels";
            check("Download Language Server installs it and starts it",
                  started && fs::is_regular_file(installed) && stateOf() == cm::LanguageServers::State::Starting);
            if (!started || stateOf() != cm::LanguageServers::State::Starting)
                std::printf("       state %d, installed %d\n", int(stateOf()), int(fs::is_regular_file(installed)));
            servers.stop("fakels");
            // With tools.download "automatic" (the default), a missing server downloads without a click
            fs::remove_all(cm::serverInstallRoot() / "fakels");
            bench_.settings().set("tools.download", "automatic");
            servers.restart("fakels");
            const bool fetched = stateOf() == cm::LanguageServers::State::Downloading &&
                                 waitFor([&] { return !servers.downloading("fakels"); }, 15000);
            check("A missing server downloads on its own, then starts", fetched && fs::is_regular_file(installed) &&
                                                                            stateOf() == cm::LanguageServers::State::Starting);
            // A copy that comes with the app is used, and nothing is downloaded
            servers.stop("fakels");
            const fs::path bundled = cm::bundledToolsRoot();
            const fs::path tools = project_.parent_path() / "app-tools";
            fs::create_directories(tools / "fakels/1.0/fakels-1.0/bin");
            fs::copy_file(installed, tools / "fakels/1.0/fakels-1.0/bin/fakels");
            fs::remove_all(cm::serverInstallRoot() / "fakels");
            cm::setBundledToolsRoot(tools);
            servers.restart("fakels");
            check("A server that comes with the app is used without a download",
                  !servers.downloading("fakels") && stateOf() == cm::LanguageServers::State::Starting &&
                      !fs::exists(cm::serverInstallRoot() / "fakels"));
            cm::setBundledToolsRoot(bundled);
            bench_.settings().set("tools.download", "ask");
            servers.stop("fakels");
            bench_.commands().run("editor.close");
            frames(1);
        }
#endif

        // Phase 8: a code extension, the tests' own (tests/extensions/hello), loaded as a pack from a folder
        if (const fs::path wasm = fs::path(CM_TEST_EXTENSIONS) / "hello.wasm"; !cm::ExtensionHost::available()) {
            std::printf("[skip] built without wasmtime, so the code extension checks didn't run\n");
        } else if (!fs::is_regular_file(wasm)) {
            std::printf("[skip] %s isn't there, so the code extension checks didn't run\n", wasm.string().c_str());
        } else {
            const fs::path packs = project_.parent_path() / "extensions";
            fs::create_directories(packs / "hello");
            fs::copy_file(wasm, packs / "hello/hello.wasm", fs::copy_options::overwrite_existing);
            writeFile(packs / "hello/codeman-extension.json",
                      R"({ "id": "hello", "name": "Hello", "version": "1", "main": "hello.wasm", "commands": [
                          { "id": "hello.files", "title": "Hello Files", "menu": "tools", "key": "Ctrl+Alt+Shift+F9" },
                          { "id": "hello.wrap", "title": "Hello Wrap" }, { "id": "hello.push", "title": "Hello Push" },
                          { "id": "hello.status", "title": "Hello Status" }, { "id": "hello.pick", "title": "Hello Pick" },
                          { "id": "hello.ask", "title": "Hello Ask" },
                          { "id": "hello.protected", "title": "Hello Protected" },
                          { "id": "hello.edit", "title": "Hello Edit" },
                          { "id": "hello.granted", "title": "Hello Granted" }, { "id": "hello.cat", "title": "Hello Cat" },
                          { "id": "hello.server", "title": "Hello Server" } ],
                        "permissions": ["process"],
                        "toolWindows": [{ "id": "hello.panel", "title": "Hello Panel", "icon": "info", "dock": "right" }] })");
            auto& host = bench_.extensionHost();
            auto& commands = bench_.commands();
            // One of the app's own, under the extension's prefix: the extension tries to add it too
            commands.add({"hello.taken", "Taken", "Self-test", [] {}});
            // Part 3: a project's settings that would grant the permission it asks for, which they can't
            // Phase 9, part 5: and a shortcut, which they can't set either (Ctrl+S trusting the project, say)
            writeFile(project_ / ".codeman/settings.json",
                      R"({ "extensions": { "permissions": { "hello": { "process": true } } },
                           "keybindings": { "project.trust": "Mod+S" } })");
            bench_.settings().reload();
            check("A project's settings can't change shortcuts",
                  bench_.keymap().commandFor(*cm::KeyChord::parse("Mod+S")) == "file.save" &&
                      bench_.keymap().shortcutText("project.trust").empty());
            bench_.loadExtensions(packs);
            check("Commands it declares are there before it starts, with their keys",
                  commands.find("hello.files") && commands.find("hello.files")->title == "Hello Files" &&
                      bench_.keymap().shortcutText("hello.files") == "Ctrl+Alt+Shift+F9");
            auto button = [&](const std::string& text) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementList buttons;
                    app_.context()->GetDocument(d)->GetElementsByTagName(buttons, "tm-button");
                    for (Rml::Element* b : buttons)
                        if (b->GetInnerRML().find(text) != std::string::npos && b->IsVisible())
                            return b;
                }
                return nullptr;
            };
            const bool asked = waitFor([&] { return button("Don't Allow") != nullptr; }, 3000);
            check("An extension that asks for a permission waits for the user, and a project's settings can't answer",
                  asked && host.state("hello") == cm::ExtensionHost::State::Stopped);
            frames(2); // laid out, to be clicked
            if (Rml::Element* dont = button("Don't Allow"))
                click(dont);
            check("Don't Allow closes it, and the extension starts without the permission",
                  waitFor([&] { return !button("Don't Allow"); }, 3000) &&
                      bench_.settings().userValue("extensions.permissions")["hello"]["process"] == false);
            fs::remove(project_ / ".codeman/settings.json");
            bench_.settings().reload();
            const bool started = waitFor([&] { return commands.find("hello.greet") != nullptr; }, 10000);
            check("A code extension starts, and its command is added",
                  started && host.state("hello") == cm::ExtensionHost::State::Running &&
                      commands.find("hello.greet")->title == "Say Hello" &&
                      commands.find("hello.greet")->category == "Hello" && commands.isEnabled("hello.greet"));
            check("It can't replace a command that isn't its own", commands.find("hello.taken")->title == "Taken");
            commands.run("hello.greet");
            auto said = [&](const std::string& text) {
                return !bench_.notifications().empty() && bench_.notifications().front().second == text;
            };
            check("Running it calls the extension, and what it shows is a notification",
                  waitFor([&] { return said("Hello: Hello from WebAssembly"); }, 5000));
            check("Its log is in the Extensions window", bench_.extensionLog().lineCount() >= 4);
            // A command that never returns: the extension is stopped, the app carries on
            commands.add({"hello.loop", "Loop", "Hello", [&host] { host.runCommand("hello", "hello.loop"); }});
            commands.run("hello.loop");
            check("An extension that runs too long is stopped, and says why",
                  waitFor([&] { return said("Hello stopped: a call ran longer than 2 s"); }, 6000) &&
                      host.state("hello") == cm::ExtensionHost::State::Stopped && !commands.isEnabled("hello.greet"));
            commands.run("extensions.restart");
            check("Restart Extensions starts it again",
                  waitFor([&] { return host.state("hello") == cm::ExtensionHost::State::Running; }, 10000) &&
                      commands.isEnabled("hello.greet"));

            // Part 2: the host API, against the real project and editors
            auto& log = bench_.extensionLog();
            auto logged = [&](const std::string& line) { return waitFor([&] { return log.hasLine(line); }, 5000); };
            const std::string root = project_.generic_string();
            commands.run("hello.files");
            check("An extension writes and reads a file in the project, and lists a folder",
                  logged("[hello] read written by hello\n") && logged("[hello] file hello.txt") &&
                      readFile(project_ / "out/hello.txt") == "written by hello\n");
            check("A path out of the project is refused",
                  logged("[hello] outside refused: " + root + "/../outside.txt isn't in the project") &&
                      !fs::exists(project_.parent_path() / "outside.txt"));
#ifndef _WIN32
            // out/ as a link to a folder outside the project that isn't there: writing through it would create it
            {
                const fs::path outside = project_.parent_path() / "outside-dir";
                fs::remove_all(project_ / "out");
                fs::create_directory_symlink(outside, project_ / "out");
                commands.run("hello.files");
                check("A write through a link that leads nowhere is refused",
                      logged("[hello] write failed: " + root + "/out/hello.txt goes through a link that leads nowhere") &&
                          !fs::exists(outside));
                fs::remove(project_ / "out");
            }
#endif
            commands.run("hello.protected");
            check("Files the build or git act on by themselves aren't written, in any case or depth",
                  logged("[hello] refused: extensions can't write CMakeLists.txt: changing it runs the build") &&
                      logged("[hello] refused: extensions can't write build.gradle.kts: changing it runs the build") &&
                      logged("[hello] refused: extensions can't write in .GIT.") &&
                      logged("[hello] refused: extensions can't write in .git") &&
                      logged("[hello] refused: extensions can't write to a short name like GIT~1") &&
                      logged("[hello] refused: extensions can't write settings.gradle: changing it runs the build") &&
                      logged("[hello] refused: extensions can't write to a name with an invisible character: .g\u200Bit") &&
                      logged("[hello] refused: extensions can't write CMakeCache.txt: changing it runs the build") &&
                      !fs::exists(project_ / "b") &&
                      !fs::exists(project_ / "sub") && !fs::exists(project_ / "app") && !fs::exists(project_ / "x") &&
                      !fs::exists(project_ / "pom.xml") && !fs::exists(project_ / "cmake/x.cmake"));
            // An editing command works on the focused editor: only on a file the extension could write itself
            auto editIn = [&](const fs::path& file) {
                bench_.openAt(file, 0, 0);
                frames(1);
                const EditorTab* tab = bench_.editors().active();
                const std::string was = tab ? tab->editor->buffer().text() : "";
                const std::size_t lines = log.lineCount();
                commands.run("hello.edit");
                waitFor([&] { return log.lineCount() > lines; }, 5000);
                const bool changed = tab && tab->editor->buffer().text() != was;
                if (changed)
                    commands.run("edit.undo");
                return changed;
            };
            const fs::path outsideFile = project_.parent_path() / "outside-edit.txt";
            writeFile(outsideFile, "one\ntwo\n");
            const bool editsOutside = editIn(outsideFile);
            const bool editsCMake = editIn(project_ / "CMakeLists.txt");
            const bool editsReadme = editIn(project_ / "README.md");
            check("An extension's editing command works only where it could write", !editsOutside && !editsCMake &&
                                                                                        editsReadme);
            bench_.openAt(outsideFile, 0, 0);
            bench_.editors().closeActive();
            fs::remove(outsideFile);
            commands.run("hello.push");
            check("An extension can't run a command like Push", logged("[hello] didn't run vcs.push") &&
                                                                     logged("[hello] may not run vcs.push"));
            bench_.openAt(project_ / "README.md", 0, 0);
            const EditorTab* readme = bench_.editors().active();
            const std::string before = readme ? readme->editor->buffer().text() : "";
            const std::size_t at = before.find("A project");
            bench_.openAt(project_ / "README.md", at == std::string::npos ? 0 : at, 9); // "A project" selected
            frames(1);
            commands.run("hello.wrap");
            check("It edits the selection in the editor, as one step to undo",
                  at != std::string::npos && logged("[hello] wrapped " + (project_ / "README.md").generic_string()) &&
                      readme->editor->buffer().text().find("<<A project>>") == at);
            commands.run("file.save");
            check("It's told of a save it subscribed to",
                  logged("[hello] event saved " + (project_ / "README.md").generic_string()));
            commands.run("edit.undo");
            commands.run("file.save");
            check("Undo takes the edit back", readme && readme->editor->buffer().text() == before);
            commands.run("hello.status");
            check("Its status bar item shows, with its text",
                  waitFor([&] { return document_->GetElementById("status-extensions")->GetInnerRML().find("Hello!") !=
                                       std::string::npos; }, 5000));
            auto& quick = bench_.quickOpen();
            commands.run("hello.pick");
            const bool picking = waitFor([&] { return quick.isOpen() && quick.title() == "Pick a fruit"; }, 5000);
            const auto items = quick.items();
            if (picking && items.size() == 3) {
                items[1].run();
                quick.close();
            }
            check("A quick pick shows its items, and the choice gets back to it",
                  picking && items.size() == 3 && logged("[hello] picked Banana"));
            commands.run("hello.pick");
            waitFor([&] { return quick.isOpen(); }, 5000);
            key(SDLK_ESCAPE);
            check("Closing it chooses nothing", logged("[hello] picked nothing"));

            // Part 3: permissions. It was refused process above, and runs without it
            commands.run("hello.granted");
            commands.run("hello.cat");
            check("Refused a permission, it runs without it",
                  logged("[hello] granted nothing") &&
                      logged("[hello] run refused: the extension doesn't have the process permission: ask for it in "
                             "the manifest's \"permissions\""));
            commands.run("extensions.permissions");
            const bool listed = waitFor([&] { return quick.isOpen(); }, 3000);
            bool toggled = false;
            const auto listedItems = quick.items();
            for (const auto& item : listedItems)
                if (item.text.rfind("Hello: process", 0) == 0) {
                    item.run();
                    toggled = true;
                    break;
                }
            quick.close();
            const bool restarted = waitFor([&] { return host.state("hello") == cm::ExtensionHost::State::Running &&
                                                        host.permissions("hello") == cm::PermissionProcess; },
                                           10000);
            commands.run("hello.cat");
            check("Extension Permissions allows it, and it runs programs from then on",
                  listed && toggled && restarted && logged("[hello] exit 0: piped in") &&
                      bench_.settings().userValue("extensions.permissions")["hello"]["process"] == true);
            // Part 4: its tool window
            {
                cm::ToolWindows& tools = bench_.toolWindows();
                cm::ExtensionPanel* panel = bench_.extensionPanel("hello.panel");
                check("The tool window it declares is on a bar, with a command to show it",
                      tools.has("hello.panel") && tools.dock("hello.panel") == cm::Dock::Right && panel &&
                          commands.find("view.tool.hello.panel"));
                auto shows = [&](const std::string& what) {
                    return panel && panel->root()->GetInnerRML().find(what) != std::string::npos;
                };
                commands.run("view.tool.hello.panel");
                const bool filled = waitFor([&] { return panel && panel->hasMarkup() && shows("Clicked 0 times"); }, 5000);
                check("Showing it tells the extension, which fills it with kit components",
                      filled && logged("[hello] panel shown") && panel->root()->QuerySelector("tm-button") &&
                          panel->root()->QuerySelector("tm-list-row") && panel->root()->QuerySelector("[data-panel-field]"));
                frames(2);
                snap("extension-panel.png");
                if (Rml::Element* add = button("Add one"))
                    click(add);
                check("A click goes to the extension, and the data it sends back shows",
                      waitFor([&] { return shows("Clicked 1 times"); }, 5000) && logged("[hello] add one"));
                if (panel)
                    if (Rml::Element* field = panel->root()->QuerySelector("[data-panel-field]")) {
                        tmui::TextField(field).focus();
                        frames(1);
                        text("an");
                    }
                auto rows = [&] {
                    Rml::ElementList list;
                    if (panel)
                        panel->root()->QuerySelectorAll(list, "tm-list-row");
                    return list;
                };
                const bool filtered = waitFor([&] { return rows().size() == 1 && shows("Banana"); }, 5000);
                Rml::Element* field = panel ? panel->root()->QuerySelector("[data-panel-field]") : nullptr;
                Rml::Element* focused = app_.context()->GetFocusElement();
                bool inField = false;
                for (Rml::Element* e = focused; e && field; e = e->GetParentNode())
                    inField = inField || e == field;
                check("Typing goes to the extension, and the field keeps its text and focus through the new render",
                      filtered && logged("[hello] filter an") && field && tmui::TextField(field).value() == "an" && inField);
                frames(2);
                if (const auto list = rows(); !list.empty())
                    click(list.front());
                check("Clicking a row sends its value", logged("[hello] open Banana"));
                tools.hide("hello.panel");
                check("Hiding it tells the extension", logged("[hello] panel hidden"));
            }
            bench_.openAt(project_ / "src/main.cpp", 0, 0);
            frames(1);
            EditorTab* cppTab = bench_.editors().active();
            const std::string before3 = cppTab ? bench_.languageServers().serverIdFor(*cppTab) : "";
            commands.run("hello.server");
            check("It adds a language server, which serves its language's files in place of the pack's",
                  logged("[hello] server added") && cppTab &&
                      waitFor([&] { return bench_.languageServers().serverIdFor(*cppTab) == "hello.lsp"; }, 3000));
            host.stop("hello");
            check("Its tool window says it isn't running",
                  bench_.extensionPanel("hello.panel") &&
                      waitFor([&] { return bench_.extensionPanel("hello.panel")->root()->GetInnerRML().find("Hello isn't running") !=
                                           std::string::npos; }, 3000));
            check("Its server goes when it stops, and the pack's serves the files again",
                  cppTab && waitFor([&] { return bench_.languageServers().serverIdFor(*cppTab) == before3; }, 3000) &&
                      !cm::packRegistry().server("hello.lsp"));
            check("Its status bar item goes when it stops",
                  waitFor([&] { return document_->GetElementById("status-extensions")->GetNumChildren() == 0; }, 5000));
            fs::remove_all(project_ / "out");

            // Part 5: the extension manager, installing into the data folder's extensions
            {
                const fs::path installed = bench_.extensionsFolder();
                auto menuItem = [&](const std::string& text) -> Rml::Element* {
                    for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                        Rml::ElementList items;
                        app_.context()->GetDocument(d)->QuerySelectorAll(items, ".tm-menu-item");
                        for (Rml::Element* item : items)
                            if (item->GetInnerRML().find(text) != std::string::npos && item->IsVisible())
                                return item;
                    }
                    return nullptr;
                };
                auto row = [&](const std::string& id) -> Rml::Element* {
                    Rml::Element* manager = document_->GetElementById("extensions-manager");
                    return manager ? manager->QuerySelector("[data-extension=\"" + id + "\"]") : nullptr;
                };
                auto rowSays = [&](const std::string& id, const std::string& text) {
                    Rml::Element* r = row(id);
                    return r && r->GetInnerRML().find(text) != std::string::npos;
                };
                // Picks [item] in the menu of [id]'s row
                auto fromMenu = [&](const std::string& id, const std::string& item) {
                    Rml::Element* r = row(id);
                    if (Rml::Element* more = r ? r->QuerySelector(".cm-ext-more") : nullptr) {
                        // The list can be taller than the window
                        more->ScrollIntoView(false);
                        frames(2);
                        click(more);
                        frames(2);
                        if (Rml::Element* choice = menuItem(item)) {
                            click(choice);
                            frames(2);
                            return true;
                        }
                    }
                    return false;
                };
                // A button in the dialog that's open, not the window's own Install
                auto dialogButton = [&](const std::string& text) -> Rml::Element* {
                    for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                        Rml::ElementList buttons;
                        app_.context()->GetDocument(d)->QuerySelectorAll(buttons, ".tm-dialog tm-button");
                        for (Rml::Element* b : buttons)
                            if (b->GetInnerRML().find(text) != std::string::npos && b->IsVisible())
                                return b;
                    }
                    return nullptr;
                };
                auto confirm = [&](const std::string& verb) {
                    if (!waitFor([&] { return dialogButton(verb) != nullptr && !bench_.installingExtension(); }, 10000))
                        return false;
                    frames(2);
                    click(dialogButton(verb));
                    frames(2);
                    return true;
                };
                bench_.toolWindows().show("extensions", false);
                bench_.showExtensionsView("Installed");
                frames(1);

                // A code extension, from a folder: the tests' hello component under another id
                const fs::path greetSource = project_.parent_path() / "greet-src";
                fs::create_directories(greetSource);
                fs::copy_file(wasm, greetSource / "greet.wasm", fs::copy_options::overwrite_existing);
                writeFile(greetSource / "codeman-extension.json",
                          R"({ "id": "greet", "name": "Greet", "version": "1.0", "main": "greet.wasm",
                               "description": "Says hello" })");
                // What a pack with its id from somewhere else was allowed: the new one doesn't get it
                bench_.settings().set("extensions.permissions", {{"greet", {{"process", true}}}});
                std::string error;
                bench_.installExtensionFrom(*cm::originOf(greetSource.string(), error));
                const bool asked = waitFor([&] { return dialogButton("Install") && !bench_.installingExtension(); }, 10000);
                check("Installing from a folder asks first, saying what it is",
                      asked && [&] {
                          for (int d = 0; d < app_.context()->GetNumDocuments(); ++d)
                              if (app_.context()->GetDocument(d)->GetInnerRML().find("Install Greet?") != std::string::npos)
                                  return true;
                          return false;
                      }() && !fs::exists(installed / "greet"));
                confirm("Install");
                check("Then it's in the extensions folder, with where it came from, and starts without a restart",
                      fs::is_regular_file(installed / "greet/greet.wasm") &&
                          fs::is_regular_file(installed / "greet/.codeman-origin.json") &&
                          waitFor([&] { return host.state("greet") == cm::ExtensionHost::State::Running; }, 10000) &&
                          logged("[greet] started"));
                check("It's listed, with its version, where it came from, and no problems",
                      waitFor([&] { return rowSays("greet", "Greet 1.0") && rowSays("greet", "from " + greetSource.string()) &&
                                           rowSays("greet", "Code"); }, 3000));
                check("What its id was allowed before is forgotten",
                      bench_.settings().userValue("extensions.permissions").value("greet", nlohmann::json()).is_null());

                fromMenu("greet", "Turn Off");
                check("Turning it off stops it, and says so in the list",
                      waitFor([&] { return host.state("greet") == cm::ExtensionHost::State::Stopped && rowSays("greet", "Off"); }, 5000) &&
                          bench_.settings().userValue("extensions.greet.enabled") == false);
                fromMenu("greet", "Turn On");
                check("Turning it on starts it again",
                      waitFor([&] { return host.state("greet") == cm::ExtensionHost::State::Running; }, 10000));

                // A new version where it came from
                writeFile(greetSource / "codeman-extension.json",
                          R"({ "id": "greet", "name": "Greet", "version": "1.1", "main": "greet.wasm" })");
                fromMenu("greet", "Update");
                const bool updateAsked = waitFor([&] { return dialogButton("Update") && !bench_.installingExtension(); }, 10000);
                confirm("Update");
                check("Update installs it again from where it came from, and restarts it",
                      updateAsked && waitFor([&] { return rowSays("greet", "Greet 1.1"); }, 5000) &&
                          waitFor([&] { return host.state("greet") == cm::ExtensionHost::State::Running; }, 10000));

                // A language pack, from an archive: it waits for a restart
                cm::writeZip(project_.parent_path() / "lang.cmx",
                             {{"lang/codeman-extension.json",
                               R"({ "id": "selftest-lang", "name": "Self-Test Language", "version": "0.1",
                                    "languages": [{ "id": "selftestlang", "name": "STL", "extensions": [".stl1"] }] })"}});
                bench_.installExtensionFrom(*cm::originOf((project_.parent_path() / "lang.cmx").string(), error));
                confirm("Install");
                frames(2);
                snap("extension-manager.png");
                check("A language pack from a .cmx archive is installed, and the list says it needs a restart",
                      fs::is_regular_file(installed / "selftest-lang/codeman-extension.json") &&
                          waitFor([&] { return rowSays("selftest-lang", "Restart") &&
                                               document_->GetElementById("extensions-manager")->GetInnerRML().find(
                                                   "Restart CodeMan to finish") != std::string::npos; }, 3000));

                // One that's broken, put there by hand
                writeFile(installed / "broken/codeman-extension.json", "{ nope");
                commands.run("extensions.manage");
                check("A pack that can't be read is listed, with why",
                      waitFor([&] { return rowSays("broken", "can't be read"); }, 3000));
                fromMenu("broken", "Remove");
                confirm("Remove");
                check("And can be removed", !fs::exists(installed / "broken") && !row("broken"));

                // Cancelling an install leaves nothing
                bench_.installExtensionFrom(*cm::originOf(greetSource.string(), error));
                waitFor([&] { return dialogButton("Replace") != nullptr; }, 10000);
                frames(2);
                click(dialogButton("Cancel"));
                frames(2);
                bool leftovers = false;
                for (const auto& entry : fs::directory_iterator(installed))
                    leftovers = leftovers || entry.path().filename().string()[0] == '.';
                check("Cancelling an install leaves nothing behind", !leftovers);

                fromMenu("greet", "Remove");
                confirm("Remove");
                check("Removing it stops it and deletes its folder",
                      waitFor([&] { return host.state("greet") == cm::ExtensionHost::State::Stopped; }, 5000) &&
                          !fs::exists(installed / "greet") && !row("greet"));

                // A git URL that isn't one git may clone
                commands.run("extensions.install");
                frames(2);
                if (Rml::Element* git = [&]() -> Rml::Element* {
                        Rml::ElementList items;
                        for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                            app_.context()->GetDocument(d)->QuerySelectorAll(items, ".cm-quick-item, .tm-list-row, tm-list-row");
                            for (Rml::Element* e : items)
                                if (e->GetInnerRML().find("From Git URL") != std::string::npos && e->IsVisible())
                                    return e;
                        }
                        return nullptr;
                    }())
                    click(git);
                frames(2);
                if (Rml::Element* url = app_.context()->GetFocusElement()) {
                    (void)url;
                    text("file:///etc");
                    frames(1);
                    if (Rml::Element* install = dialogButton("Install"))
                        click(install);
                    frames(2);
                }
                Rml::Element* urlField = nullptr;
                for (int d = 0; d < app_.context()->GetNumDocuments() && !urlField; ++d)
                    urlField = app_.context()->GetDocument(d)->GetElementById("extension-git-url");
                check("A file:// URL isn't cloned: the dialog says why",
                      urlField && urlField->GetInnerRML().find("not unencrypted or local ones") != std::string::npos &&
                          !bench_.installingExtension());
                if (Rml::Element* cancel = dialogButton("Cancel"))
                    click(cancel);
                frames(2);
                // Nothing left open for what follows
                for (int i = 0; i < 3; ++i) {
                    key(SDLK_ESCAPE);
                    frames(1);
                }
                bench_.toolWindows().hide("extensions");
            }
        }

        // Phase 4: the project as CMake sees it, when cmake is installed
        if (cm::findOnPath("cmake").empty()) {
            std::printf("[skip] cmake isn't installed, so the CMake checks didn't run\n");
        } else {
            auto& cmake = bench_.cmake();
            const fs::path build = project_ / "cmake-build-debug";
            writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo CXX)\n"
                                                   "add_executable(demo src/main.cpp)\n");
            check("A CMake project isn't configured until it's trusted",
                  cmake.active() && cmake.state() == cm::CMakeProjects::State::Untrusted && !fs::exists(build) &&
                      cmake.profile() && cmake.profile()->name == "Debug");
            bench_.commands().run("cmake.reload");
            const bool configured = waitFor([&] { return !cmake.busy(); }, 60000);
            const cm::CMakeTarget* demo = cmake.model().target("demo");
            check("Reload CMake Project configures it, and its targets come from the File API",
                  configured && cmake.state() == cm::CMakeProjects::State::Ready && demo && demo->type == "EXECUTABLE" &&
                      demo->sources == std::vector<fs::path>{project_ / "src/main.cpp"} && cmake.trusted());
            if (cmake.state() != cm::CMakeProjects::State::Ready)
                std::printf("       %s\n", cmake.output().c_str());
            check("Its output is in the CMake window", tools.visible("cmake") &&
                                                           bench_.cmakeView().lineCount() > 3 &&
                                                           cmake.output().find("Found 1 target") != std::string::npos);
            check("Language servers are pointed at its compile_commands.json",
                  fs::is_regular_file(build / "compile_commands.json") &&
                      bench_.languageServers().compileCommandsDir() == build);
            if (const cm::LanguageServerDef* clangd = cm::packRegistry().server("clangd");
                clangd && !cm::findServerProgram(*clangd).empty()) {
                bench_.openAt(project_ / "src/main.cpp", 0, 0);
                frames(2);
                const std::string wanted = "--compile-commands-dir=" + build.string();
                const bool given = waitFor([&] {
                    for (const auto& s : bench_.languageServers().statuses())
                        if (s.id == "clangd" && std::find(s.command.begin(), s.command.end(), wanted) != s.command.end())
                            return true;
                    return false;
                }, 15000);
                check("clangd starts with --compile-commands-dir for the build folder", given);
                bench_.commands().run("editor.close");
                frames(1);
            }

            // Editing CMakeLists.txt configures it again, through the file watcher
            const int runs = cmake.runs();
            writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo CXX)\n"
                                                   "add_executable(demo src/main.cpp)\nadd_library(shapes STATIC src/shapes.cpp)\n");
            const bool again = waitFor([&] { return cmake.runs() > runs && !cmake.busy(); }, 60000);
            check("Changing CMakeLists.txt reconfigures, and the new target shows",
                  again && cmake.model().target("shapes") && cmake.model().targets.front().name == "demo");

            // A broken CMakeLists.txt: said, and the last good model stays
            writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo CXX)\n"
                                                   "add_executable(demo src/nowhere.cpp)\n");
            const int before = cmake.runs();
            bench_.commands().run("cmake.reload");
            waitFor([&] { return cmake.runs() > before && !cmake.busy(); }, 60000);
            check("A CMake error fails the configure and keeps the last model",
                  cmake.state() == cm::CMakeProjects::State::Failed && cmake.model().target("shapes") &&
                      cmake.output().find("CMake Error") != std::string::npos);
            writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo CXX)\n"
                                                   "add_executable(demo src/main.cpp)\n"
                                                   "add_custom_target(slow COMMAND ${CMAKE_COMMAND} -E sleep 30)\n");
            writeFile(project_ / "src/main.cpp", "int main() { return 0; }\n");
            const int fixed = cmake.runs();
            bench_.commands().run("cmake.reload");
            // Building while CMake configures waits for it
            auto& builds = bench_.builds();
            bench_.commands().run("build.build");
            check("A build waits for the configure that's running",
                  builds.state() == cm::Builds::State::Waiting && tools.visible("build"));
            waitFor([&] { return cmake.runs() > fixed && !cmake.busy(); }, 60000);
            const cm::Session saved = bench_.currentSession();
            check("The session keeps the trust and the profile",
                  cmake.state() == cm::CMakeProjects::State::Ready && saved.trusted && saved.cmakeProfile == "Debug");
            tools.hide("cmake");
            frames(1);

            // Phase 4, part 2: building
            Rml::Element* targetWidget = document_->GetElementById("build-target");
            check("The top bar shows the run configuration made for the executable",
                  targetWidget && !targetWidget->IsClassSet("cm-hidden") &&
                      document_->GetElementById("build-target-name")->GetInnerRML() == "demo" &&
                      bench_.runs().selected() && bench_.runs().selected()->target == "demo" &&
                      !document_->GetElementById("run-button")->IsClassSet("cm-hidden"));
            waitFor([&] { return !builds.busy(); }, 120000);
            const cm::CMakeTarget* demoTarget = cmake.model().target("demo");
            const fs::path artifact = demoTarget && !demoTarget->artifacts.empty() ? demoTarget->artifacts.front() : fs::path();
            check("Build builds the chosen configuration's target once CMake is done",
                  builds.state() == cm::Builds::State::Succeeded && !artifact.empty() && fs::exists(artifact) &&
                      builds.output().find("Build demo finished") != std::string::npos &&
                      bench_.buildView().lineCount() > 2);
            if (builds.state() != cm::Builds::State::Succeeded || !fs::exists(artifact) || builds.output().find("Build demo finished") == std::string::npos)
                std::printf("       state %d, artifact %s\n%s\n", int(builds.state()), artifact.string().c_str(), builds.output().c_str());

            // An error: a problem with its file and line, and clicking it opens the file there
            builds.setTarget("demo");
            writeFile(project_ / "src/main.cpp", "int main() {\n    return nope;\n}\n");
            int runs0 = builds.runs();
            bench_.commands().run("build.build");
            waitFor([&] { return builds.runs() > runs0; }, 120000);
            const cm::BuildProblem* error = nullptr;
            for (const cm::BuildProblem& p : builds.problems())
                if (!error && p.severity == cm::BuildProblem::Severity::Error && !p.file.empty())
                    error = &p;
            check("A compile error fails the build, with the error's file and line",
                  builds.state() == cm::Builds::State::Failed && builds.errors() >= 1 && error &&
                      error->file == project_ / "src/main.cpp" && error->line == 2 &&
                      builds.title() == "Build demo");
            Rml::ElementList links;
            document_->GetElementsByClassName(links, "cm-output-link");
            Rml::Element* link = links.empty() ? nullptr : links.front();
            if (link) {
                link->ScrollIntoView(false);
                frames(1);
                click(link);
            }
            const bool opened = waitFor([&] {
                const cm::EditorTab* tab = bench_.editors().active();
                return tab && tab->path == project_ / "src/main.cpp" && tab->editor->caretLine() == 1;
            }, 3000);
            check("Clicking the error opens its file at its line", link && opened);
            bench_.commands().run("editor.close");
            frames(1);

            // Clean takes the outputs away; Rebuild builds them again
            writeFile(project_ / "src/main.cpp", "int main() { return 0; }\n");
            runs0 = builds.runs();
            bench_.commands().run("build.clean");
            waitFor([&] { return builds.runs() > runs0; }, 120000);
            check("Clean removes what was built", builds.state() == cm::Builds::State::Succeeded && !fs::exists(artifact));
            runs0 = builds.runs();
            bench_.commands().run("build.rebuild");
            waitFor([&] { return builds.runs() > runs0; }, 120000);
            check("Rebuild builds the chosen target again",
                  builds.state() == cm::Builds::State::Succeeded && fs::exists(artifact) &&
                      builds.output().find("--clean-first") != std::string::npos);

            // Stop ends a build at once
            builds.setTarget("slow");
            bench_.commands().run("build.build");
            frames(2);
            const bool building = builds.state() == cm::Builds::State::Building &&
                                  !document_->GetElementById("build-stop-button")->IsClassSet("cm-hidden");
            const auto stopAt = std::chrono::steady_clock::now();
            bench_.commands().run("build.stop");
            if (!building || builds.state() != cm::Builds::State::Stopped)
                std::printf("       state %d, stop button hidden %d\n%s\n", int(builds.state()),
                            int(document_->GetElementById("build-stop-button")->IsClassSet("cm-hidden")), builds.output().c_str());
            check("Stop Build ends a build",
                  building && builds.state() == cm::Builds::State::Stopped &&
                      std::chrono::steady_clock::now() - stopAt < std::chrono::seconds(5));
            builds.setTarget("demo");
            check("The session keeps the build target", bench_.currentSession().buildTarget == "demo");
            tools.hide("build");
            frames(1);

            // Phase 4, part 3: running
            auto& runner = bench_.runs();
            writeFile(project_ / "src/main.cpp",
                      "#include <cstdio>\n#include <cstdlib>\n#include <filesystem>\n#include <iostream>\n#include <string>\n"
                      "int main(int argc, char** argv) {\n"
                      "    for (int i = 1; i < argc; ++i) std::printf(\"arg[%s]\\n\", argv[i]);\n"
                      "    const char* v = std::getenv(\"CM_RUN_VALUE\");\n"
                      "    std::printf(\"env[%s]\\n\", v ? v : \"\");\n"
                      "    std::printf(\"cwd[%s]\\n\", std::filesystem::current_path().string().c_str());\n"
                      "    std::printf(\"%s:2: check failed\\n\", __FILE__);\n"
                      "    std::fflush(stdout);\n"
                      "    std::string line;\n"
                      "    std::getline(std::cin, line);\n"
                      "    std::printf(\"got[%s]\\n\", line.c_str());\n"
                      "    return 3;\n"
                      "}\n");
            {
                std::vector<cm::RunConfiguration> configs = runner.configurations();
                if (!configs.empty()) {
                    configs[0].arguments = "one \"two words\"";
                    configs[0].environment = "CM_RUN_VALUE=hello";
                    configs[0].workingDir = "src";
                    configs[0].generated = false;
                }
                runner.setConfigurations(configs);
                runner.select("demo");
            }
            int ran = runner.runs();
            bench_.commands().run("run.run");
            const bool started = waitFor([&] { return runner.running() && runner.output().find("cwd[") != std::string::npos; }, 120000);
            check("Run builds the target, then runs it with its arguments, environment and folder",
                  started && tools.visible("run") && runner.output().find("arg[one]\narg[two words]\n") != std::string::npos &&
                      runner.output().find("env[hello]") != std::string::npos &&
                      runner.output().find("cwd[" + (project_ / "src").string() + "]") != std::string::npos);
            if (!started)
                std::printf("       %s\n%s\n", runner.output().c_str(), builds.output().c_str());
            if (runner.problems().size() != 1)
                std::printf("       %zu problems\n%s\n", runner.problems().size(), runner.output().c_str());
            check("file:line in its output is a problem",
                  runner.problems().size() == 1 && runner.problems()[0].file == project_ / "src/main.cpp" &&
                      runner.problems()[0].line == 2);
            if (bench_.runView().onInput)
                bench_.runView().onInput("ping");
            waitFor([&] { return runner.runs() > ran; }, 10000);
            check("A typed line goes to its input, and its exit code shows",
                  runner.state() == cm::Runs::State::Exited && runner.exitCode() == 3 &&
                      runner.output().find("got[ping]") != std::string::npos &&
                      runner.output().find("Process finished with exit code 3") != std::string::npos);

            snap("run.png");
            // Stop ends it
            ran = runner.runs();
            bench_.commands().run("run.run");
            waitFor([&] { return runner.running(); }, 60000);
            bench_.commands().run("run.stop");
            check("Stop ends a running program", runner.state() == cm::Runs::State::Stopped && runner.runs() > ran);

            // A failed build doesn't run
            writeFile(project_ / "src/main.cpp", "int main() { return nope; }\n");
            ran = runner.runs();
            bench_.commands().run("run.run");
            waitFor([&] { return runner.runs() > ran; }, 120000);
            check("A failed build doesn't run",
                  runner.state() == cm::Runs::State::Failed && runner.output().find("didn't run") != std::string::npos &&
                      tools.visible("build"));
            writeFile(project_ / "src/main.cpp", "int main() { return 0; }\n");

            // Edit Configurations: a change in the dialog is saved
            bench_.commands().run("run.editConfigurations");
            frames(2);
            Rml::Element* argumentsInput = nullptr;
            Rml::Element* saveButton = nullptr;
            for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                Rml::ElementList found;
                doc->GetElementsByClassName(found, "cm-run-config-fields");
                if (!found.empty() && found.front()->GetNumChildren() > 2)
                    argumentsInput = found.front()->GetChild(2);
                if (Rml::Element* actions = doc->GetElementById("tm-dialog-actions"); actions && actions->GetNumChildren() > 0)
                    saveButton = actions->GetChild(actions->GetNumChildren() - 1);
            }
            if (argumentsInput && saveButton) {
                tmui::TextField(argumentsInput).setValue("--fast");
                frames(1);
                snap("run-configurations.png");
                click(saveButton);
            }
            check("Edit Configurations saves a change",
                  argumentsInput && saveButton && runner.selected() && runner.selected()->arguments == "--fast" &&
                      !runner.selected()->generated);
            const cm::Session runSession = bench_.currentSession();
            check("The session keeps the run configurations and the one chosen",
                  runSession.runConfiguration == "demo" && runSession.runConfigurations.size() == runner.configurations().size() &&
                      runSession.runConfigurations[0].value("arguments", "") == "--fast");
            tools.hide("run");
            tools.hide("build");
            frames(1);

            // Phase 4, part 4: tests through CTest
            auto& tests = bench_.tests();
            writeFile(project_ / "src/main.cpp",
                      "#include <cstdio>\n#include <cstring>\n"
                      "int main(int argc, char** argv) {\n"
                      "    if (argc > 1 && !std::strcmp(argv[1], \"fail\")) { std::printf(\"%s:3: check failed\\n\", __FILE__); return 1; }\n"
                      "    if (argc > 1 && !std::strcmp(argv[1], \"skip\")) return 77;\n"
                      "    return 0;\n"
                      "}\n");
            const int listed = tests.discoveries();
            const int configuredBefore = cmake.runs();
            writeFile(project_ / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo CXX)\n"
                                                   "add_executable(demo src/main.cpp)\n"
                                                   "add_custom_target(slow COMMAND ${CMAKE_COMMAND} -E sleep 30)\n"
                                                   "enable_testing()\n"
                                                   "add_test(NAME passes COMMAND demo)\n"
                                                   "add_test(NAME Suite.fails COMMAND demo fail)\n"
                                                   "add_test(NAME Suite.skips COMMAND demo skip)\n"
                                                   "set_tests_properties(Suite.skips PROPERTIES SKIP_RETURN_CODE 77)\n");
            const bool listedTests = waitFor([&] {
                return cmake.runs() > configuredBefore && !cmake.busy() && tests.discoveries() > listed && !tests.discovering() &&
                       tests.items().size() == 3;
            }, 60000);
            frames(2);
            const cm::Tests::Item* failing = tests.find("Suite.fails");
            if (!listedTests || !failing || bench_.testsView().rowCount() != 4)
                std::printf("       listed %d, %zu tests, file %s line %d, rows %zu\n", int(listedTests), tests.items().size(),
                            failing ? failing->info.file.string().c_str() : "-", failing ? failing->info.line : 0,
                            bench_.testsView().rowCount());
            check("A configure lists the project's tests, grouped by suite",
                  listedTests && failing && failing->info.file == project_ / "CMakeLists.txt" && failing->info.line == 7 &&
                      bench_.testsView().rowCount() == 4);
            int testRuns = tests.runs();
            bench_.commands().run("test.runAll");
            waitFor([&] { return tests.runs() > testRuns; }, 120000);
            frames(2);
            auto statusOf = [&](const char* name) {
                const cm::Tests::Item* item = tests.find(name);
                return item ? item->status : cm::TestStatus::NotRun;
            };
            check("Run All Tests builds and runs them: one passes, one fails, one is skipped",
                  tools.visible("tests") && statusOf("passes") == cm::TestStatus::Passed &&
                      statusOf("Suite.fails") == cm::TestStatus::Failed && statusOf("Suite.skips") == cm::TestStatus::Skipped);
            if (statusOf("Suite.fails") != cm::TestStatus::Failed)
                std::printf("       %s\n", tests.output().c_str());
            bench_.testsView().select("Suite.fails");
            frames(2);
            Rml::ElementList testLinks;
            document_->GetElementById("tests")->GetElementsByClassName(testLinks, "cm-output-link");
            failing = tests.find("Suite.fails");
            check("A failed test's output is shown, with its place clickable",
                  failing && failing->output.size() == 1 && testLinks.size() == 1);
            writeFile(project_ / "src/main.cpp", "int main() { return 0; }\n");
            testRuns = tests.runs();
            bench_.commands().run("test.rerunFailed");
            waitFor([&] { return tests.runs() > testRuns; }, 120000);
            check("Rerun Failed Tests runs only the failed one, and it passes now",
                  statusOf("Suite.fails") == cm::TestStatus::Passed && tests.output().find("^(Suite\\.fails)$") != std::string::npos &&
                      tests.output().find("Start 1: passes") == std::string::npos);
            snap("tests.png");
            tools.hide("tests");
            tools.hide("build");
            frames(1);

            // Phase 4, part 5: toolchains
            const std::vector<cm::Toolchain> toolchains = cmake.toolchains();
            bench_.commands().run("cmake.toolchains");
            frames(2);
            std::size_t toolchainRows = 0;
            Rml::Element* cancel = nullptr;
            for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                Rml::ElementList found;
                app_.context()->GetDocument(d)->GetElementsByClassName(found, "cm-toolchains");
                if (!found.empty()) {
                    toolchainRows = std::size_t(found.front()->GetNumChildren());
                    if (Rml::Element* actions = app_.context()->GetDocument(d)->GetElementById("tm-dialog-actions"))
                        cancel = actions->GetChild(0);
                }
            }
            check("Toolchains lists the default and each toolchain found", toolchainRows == toolchains.size() + 1);
            click(cancel);
            frames(2);
            if (toolchains.empty()) {
                std::printf("[skip] no GCC or Clang on PATH, so choosing a toolchain wasn't checked\n");
            } else {
                const cm::Toolchain chosen = toolchains.front();
                const int before = cmake.runs();
                bench_.settings().set("cmake.toolchain", chosen.id);
                waitFor([&] { return cmake.runs() > before && !cmake.busy(); }, 120000);
                const cm::CMakeProfile* profile = cmake.profile();
                check("Choosing a toolchain configures with its compilers in a folder of its own",
                      cmake.state() == cm::CMakeProjects::State::Ready && profile && profile->toolchain == chosen.id &&
                          profile->buildDir.filename().string().rfind("cmake-build-debug-", 0) == 0 &&
                          cmake.output().find("-DCMAKE_CXX_COMPILER=" + chosen.cxxCompiler.string()) != std::string::npos &&
                          bench_.languageServers().compileCommandsDir() == profile->buildDir);
                if (cmake.state() != cm::CMakeProjects::State::Ready)
                    std::printf("       %s\n", cmake.output().c_str());
                const int back = cmake.runs();
                bench_.settings().set("cmake.toolchain", "");
                waitFor([&] { return cmake.runs() > back && !cmake.busy(); }, 120000);
                check("Default goes back to cmake-build-debug",
                      cmake.profile() && cmake.profile()->buildDir == project_ / "cmake-build-debug" &&
                          cmake.state() == cm::CMakeProjects::State::Ready);
            }
        }

        // Phase 4, part 6: Makefile projects, and folders with only a compile_commands.json
        if (cm::findOnPath("make").empty() || cm::findOnPath("c++").empty()) {
            std::printf("[skip] make or c++ isn't installed, so the Makefile checks didn't run\n");
        } else {
            using Kind = cm::CMakeProjects::Kind;
            auto& cmake = bench_.cmake();
            auto& builds = bench_.builds();
            auto& runner = bench_.runs();
            const fs::path made = project_.parent_path() / "make-project";
            writeFile(made / "Makefile", "CXXFLAGS = -Wall -g\n.PHONY: all clean\nall: hello\n\n"
                                         "hello: main.o\n\t$(CXX) $(CXXFLAGS) -o $@ $^\n\n"
                                         "main.o: main.cpp\n\t$(CXX) $(CXXFLAGS) -c main.cpp -o main.o\n\n"
                                         "clean:\n\trm -f hello main.o\n");
            writeFile(made / "main.cpp", "#include <cstdio>\nint main(int argc, char** argv) {\n"
                                         "    std::printf(\"made %d\\n\", argc);\n    return 0;\n}\n");
            check("Opens a Makefile project", bench_.openProject(made));
            frames(2);
            check("A Makefile project waits for trust before make runs",
                  cmake.kind() == Kind::Makefile && cmake.state() == cm::CMakeProjects::State::Untrusted &&
                      cmake.model().targets.empty());
            bench_.commands().run("make.reload");
            const bool loaded = waitFor([&] { return !cmake.busy(); }, 60000);
            const cm::CMakeTarget* hello = cmake.model().target("hello");
            check("Reload Makefile Project lists its targets, the default goal first, from make's database",
                  loaded && cmake.state() == cm::CMakeProjects::State::Ready && cmake.trusted() &&
                      !cmake.model().targets.empty() && cmake.model().targets.front().name == "all" && hello &&
                      hello->type == "EXECUTABLE" && hello->artifacts == std::vector<fs::path>{made / "hello"} &&
                      cmake.model().target("clean"));
            if (cmake.state() != cm::CMakeProjects::State::Ready || !hello)
                std::printf("       %s\n", cmake.output().c_str());
            const fs::path database = cmake.model().compileCommands;
            check("Its compile_commands.json comes from a dry run, in CodeMan's data folder, for clangd",
                  !database.empty() && readFile(database).find((made / "main.cpp").string()) != std::string::npos &&
                      database.string().rfind(made.string(), 0) != 0 && !fs::exists(made / "main.o") &&
                      bench_.languageServers().compileCommandsDir() == database.parent_path());
            check("The tool window and the top bar follow it",
                  tools.visible("cmake") && runner.selected() && runner.selected()->target == "hello" &&
                      document_->GetElementById("build-target-name")->GetInnerRML() == "hello");

            int before = runner.runs();
            bench_.commands().run("run.run");
            waitFor([&] { return runner.runs() > before && !runner.busy(); }, 120000);
            check("Run builds it with make, then runs it",
                  builds.state() == cm::Builds::State::Succeeded &&
                      builds.output().find("make -j") != std::string::npos && fs::exists(made / "hello") &&
                      runner.output().find("made 1") != std::string::npos && runner.exitCode() == 0);
            if (runner.output().find("made 1") == std::string::npos)
                std::printf("       %s\n%s\n", builds.output().c_str(), runner.output().c_str());

            writeFile(made / "main.cpp", "int main() {\n    return nope;\n}\n");
            before = builds.runs();
            bench_.commands().run("build.build");
            waitFor([&] { return builds.runs() > before; }, 120000);
            bool located = false;
            for (const cm::BuildProblem& p : builds.problems())
                located = located || (p.file == made / "main.cpp" && p.line == 2);
            check("A compile error under make is a problem with its file and line",
                  builds.state() == cm::Builds::State::Failed && located);
            before = builds.runs();
            bench_.commands().run("build.clean");
            waitFor([&] { return builds.runs() > before; }, 120000);
            check("Clean makes the clean target", builds.state() == cm::Builds::State::Succeeded &&
                                                      !fs::exists(made / "hello") && !fs::exists(made / "main.o"));
            check("Tests are CMake's only", !bench_.tests().run({}));

            // Only a compile_commands.json: language servers use it, nothing runs and nothing builds
            const fs::path plain = project_.parent_path() / "compdb-project";
            writeFile(plain / "src/a.cpp", "int main() { return 0; }\n");
            check("Opens a folder without a build system", bench_.openProject(plain));
            frames(2);
            const bool none = cmake.kind() == Kind::None && bench_.languageServers().compileCommandsDir().empty();
            writeFile(plain / "build/compile_commands.json",
                      "[{\"directory\": \"" + (plain / "build").generic_string() +
                          "\", \"command\": \"c++ -c ../src/a.cpp\", \"file\": \"../src/a.cpp\"}]\n");
            const bool found = waitFor([&] { return cmake.kind() == Kind::CompileCommands; }, 10000);
            check("A compile_commands.json that appears in build/ is given to the language servers",
                  none && found && bench_.languageServers().compileCommandsDir() == plain / "build" && !cmake.active() &&
                      document_->GetElementById("build-target")->IsClassSet("cm-hidden"));
            bench_.openProject(project_);
            frames(2);
        }

        // Phase 5, part 1: debugging with gdb
        if (cm::findOnPath("cmake").empty() || !cm::findDebugAdapter("gdb", "", cm::DebugToolchain::Gcc)) {
            std::printf("[skip] cmake or gdb isn't installed, so the debugger checks didn't run\n");
        } else {
            auto& cmake = bench_.cmake();
            auto& debugs = bench_.debugs();
            waitFor([&] { return !cmake.busy(); }, 60000);
            bench_.settings().set("debugger.adapter", "gdb");
            const fs::path mainFile = project_ / "src/main.cpp";
            writeFile(mainFile, "#include <cstdio>\n"
                                "struct Point { int x; int y; };\n"
                                "int area(const Point& p) {\n"
                                "    int a = p.x * p.y;\n"
                                "    return a;\n"
                                "}\n"
                                "int main() {\n"
                                "    Point p{3, 4};\n"
                                "    int r = area(p);\n"
                                "    std::printf(\"area %d\\n\", r);\n"
                                "    return 0;\n"
                                "}\n");
            frames(2);
            cm::EditorTab* tab = bench_.editors().open(mainFile);
            waitFor([&] { return tab && tab->editor->buffer().lineCount() >= 12; }, 5000);
            tab->editor->setCaret(tab->editor->buffer().lineStart(8));
            bench_.commands().run("debug.toggleBreakpoint");
            frames(1);
            check("Toggle Line Breakpoint puts a dot in the gutter",
                  bench_.breakpoints().find(mainFile, 8) && tab->editor->breakpoints().size() == 1 &&
                      tab->editor->breakpoints()[0].line == 8 && bench_.currentSession().breakpoints["lines"].size() == 1);

            check("The top bar has Debug", !document_->GetElementById("debug-button")->IsClassSet("cm-hidden"));
            bench_.commands().run("debug.debug");
            const bool stopped = waitFor([&] { return debugs.paused() && debugs.frame() >= 0 && !debugs.rows().empty(); }, 120000);
            if (!stopped)
                std::printf("       state %d\n%s\n", int(debugs.state()), debugs.console().c_str());
            const auto [file, line] = debugs.location();
            check("Debug builds, starts gdb and stops at the breakpoint, marked in the editor",
                  stopped && tools.visible("debug") && file == mainFile && line == 9 && debugs.stopReason() == "breakpoint" &&
                      bench_.editors().active() && bench_.editors().active()->path == mainFile &&
                      bench_.editors().active()->editor->executionLine() == 8);
            auto rowOf = [&](const std::string& name) -> std::optional<cm::Debugs::Row> {
                for (const cm::Debugs::Row& row : debugs.rows())
                    if (row.variable.name == name)
                        return row;
                return std::nullopt;
            };
            waitFor([&] { return rowOf("p").has_value(); }, 10000);
            std::optional<cm::Debugs::Row> p = rowOf("p");
            check("Locals are read at once, with p and r",
                  debugs.rows().front().scope && debugs.rows().front().expanded && p && p->variable.reference > 0 &&
                      rowOf("r"));
            if (p)
                debugs.toggle(p->path);
            waitFor([&] { return rowOf("x").has_value(); }, 10000);
            frames(2);
            check("Opening p shows its fields, and the window draws them",
                  rowOf("x") && rowOf("x")->variable.value == "3" && rowOf("y") && rowOf("y")->depth == 2 &&
                      bench_.debugView().variableRows() == debugs.rows().size() && bench_.debugView().frameRows() >= 1);
            snap("debugger.png");

            int stops = debugs.stops();
            bench_.commands().run("debug.stepInto");
            waitFor([&] { return debugs.stops() > stops && debugs.paused() && debugs.frame() >= 0; }, 20000);
            check("Step Into goes into area()",
                  debugs.frames().size() >= 2 && debugs.frames()[0].name.rfind("area", 0) == 0 && debugs.location().second == 4);
            debugs.selectFrame(1);
            frames(1);
            check("Choosing the caller's frame shows where it called from",
                  debugs.location().second == 9 && bench_.editors().active()->editor->executionLine() == 8);
            stops = debugs.stops();
            bench_.commands().run("debug.stepOut");
            waitFor([&] { return debugs.stops() > stops && debugs.paused() && debugs.frame() >= 0; }, 20000);
            check("Step Out comes back to main()", !debugs.frames().empty() && debugs.frames()[0].name == "main");
            // p opened at the last stop is open again
            waitFor([&] { return rowOf("x").has_value(); }, 10000);
            check("What was open stays open from stop to stop", rowOf("x").has_value());

            bench_.debugView().showPane(cm::DebugView::Pane::Console);
            const std::size_t consoleBefore = debugs.console().size();
            debugs.evaluate("print p.x + p.y");
            waitFor([&] { return debugs.console().find(" = 7\n", consoleBefore) != std::string::npos; }, 10000);
            check("The console runs debugger commands in the chosen frame",
                  debugs.console().find(" = 7\n", consoleBefore) != std::string::npos);
            if (debugs.console().find(" = 7\n", consoleBefore) == std::string::npos)
                std::printf("       %s\n", debugs.console().substr(consoleBefore).c_str());
            bench_.debugView().showPane(cm::DebugView::Pane::Debugger);

            const int sessions = debugs.sessions();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.sessions() > sessions; }, 20000);
            frames(1);
            check("Resume runs to the end: the program's output, its exit code, and no execution point",
                  debugs.state() == cm::Debugs::State::Exited && debugs.console().find("area 12") != std::string::npos &&
                      debugs.console().find("exit code 0") != std::string::npos &&
                      tab->editor->executionLine() == std::size_t(-1));
            if (debugs.console().find("area 12") == std::string::npos)
                std::printf("       %s\n", debugs.console().c_str());

            // Typing a line above moves the breakpoint with its line
            tab = bench_.editors().find(mainFile);
            tab->editor->setCaret(0);
            tab->editor->insertText("// moved\n");
            frames(1);
            check("A breakpoint moves with its line as lines are added above it",
                  bench_.breakpoints().find(mainFile, 9) && tab->editor->breakpoints()[0].line == 9);
            tab->editor->undo();
            frames(1);
            bench_.commands().run("file.save");

            // Stop ends a paused session at once
            bench_.commands().run("debug.debug");
            waitFor([&] { return debugs.paused(); }, 120000);
            const int before = debugs.sessions();
            bench_.commands().run("run.stop");
            frames(1);
            check("Stop ends the session", debugs.sessions() > before && debugs.state() == cm::Debugs::State::Exited &&
                                               !debugs.busy());

            // Phase 5, part 2: more breakpoints
            auto& breakpoints = bench_.breakpoints();
            bench_.commands().run("debug.removeAllBreakpoints");
            frames(1);
            check("Remove All Breakpoints empties the gutter", !breakpoints.any() && tab->editor->breakpoints().empty());
            writeFile(mainFile, "#include <cstdio>\n"
                                "#include <stdexcept>\n"
                                "struct Point { int x; int y; };\n"
                                "int area(const Point& p) {\n"
                                "    int a = p.x * p.y;\n"
                                "    return a;\n"
                                "}\n"
                                "void check(int i) {\n"
                                "    if (i == 3) throw std::runtime_error(\"three\");\n"
                                "}\n"
                                "int main() {\n"
                                "    int total = 0;\n"
                                "    for (int i = 0; i < 5; ++i) {\n"
                                "        Point p{i, 2};\n"
                                "        total += area(p);\n"
                                "    }\n"
                                "    try { for (int i = 0; i < 5; ++i) check(i); } catch (...) {}\n"
                                "    std::printf(\"total %d\\n\", total);\n"
                                "    return 0;\n"
                                "}\n");
            tab = bench_.editors().find(mainFile);
            waitFor([&] { return tab && tab->editor->buffer().lineCount() >= 20; }, 10000);
            // A breakpoint dialog's fields, and its last action (Add or Save)
            auto breakpointDialog = [&]() -> std::pair<Rml::Element*, Rml::Element*> {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementDocument* doc = app_.context()->GetDocument(d);
                    Rml::ElementList found;
                    doc->GetElementsByClassName(found, "cm-breakpoint-fields");
                    Rml::Element* actions = doc->GetElementById("tm-dialog-actions");
                    if (!found.empty() && actions && actions->GetNumChildren() > 0)
                        return {found.front(), actions->GetChild(actions->GetNumChildren() - 1)};
                }
                return {nullptr, nullptr};
            };
            // A condition and a hit count on the loop's line: the second time i >= 1, so when i is 2
            tab->editor->setCaret(tab->editor->buffer().lineStart(14));
            bench_.commands().run("debug.editBreakpoint");
            frames(2);
            auto [fields, save] = breakpointDialog();
            if (fields && save && fields->GetNumChildren() >= 4) {
                tmui::TextField(fields->GetChild(1)).setValue("i >= 1");
                tmui::TextField(fields->GetChild(2)).setValue("2");
                frames(1);
                snap("breakpoint-dialog.png");
                click(save);
                frames(1);
            }
            const cm::LineBreakpoint* conditional = breakpoints.find(mainFile, 14);
            check("Edit Breakpoint adds one with a condition and a hit count, marked in the gutter",
                  conditional && conditional->condition == "i >= 1" && conditional->hitCondition == "2" &&
                      tab->editor->breakpoints().size() == 1 && tab->editor->breakpoints()[0].conditional &&
                      bench_.currentSession().breakpoints["lines"][0].value("condition", "") == "i >= 1");
            // A logpoint in area()
            tab->editor->setCaret(tab->editor->buffer().lineStart(4));
            bench_.commands().run("debug.editBreakpoint");
            frames(2);
            std::tie(fields, save) = breakpointDialog();
            if (fields && save && fields->GetNumChildren() >= 4) {
                tmui::TextField(fields->GetChild(3)).setValue("area of {p.x}");
                click(save);
                frames(1);
            }
            check("A log message makes a logpoint, a diamond in the gutter",
                  breakpoints.find(mainFile, 4) && breakpoints.find(mainFile, 4)->logpoint() &&
                      tab->editor->breakpoints().size() == 2 && tab->editor->breakpoints()[0].log);
            // A function breakpoint on check(), when i is 1
            bench_.debugView().onAddFunctionBreakpoint();
            frames(2);
            std::tie(fields, save) = breakpointDialog();
            if (fields && save && fields->GetNumChildren() >= 4) {
                tmui::TextField(fields->GetChild(0)).setValue("check");
                tmui::TextField(fields->GetChild(2)).setValue("i == 1");
                click(save);
                frames(1);
            }
            check("Add Function Breakpoint adds one, and shows the list",
                  breakpoints.functions().size() == 1 && breakpoints.functions()[0].name == "check" &&
                      breakpoints.functions()[0].condition == "i == 1" && tools.visible("debug") &&
                      bench_.debugView().pane() == cm::DebugView::Pane::Breakpoints);
            // C++ exceptions when thrown; a breakpoint on printf(), turned off
            bench_.debugView().onBreakpointEnable("Xthrown", true);
            tab->editor->setCaret(tab->editor->buffer().lineStart(17));
            bench_.commands().run("debug.toggleBreakpoint");
            bench_.commands().run("debug.toggleBreakpointEnabled");
            frames(2);
            check("The list has each breakpoint, and the exceptions; one can be turned off",
                  breakpoints.exceptionsThrown() && breakpoints.find(mainFile, 17) && !breakpoints.find(mainFile, 17)->enabled &&
                      !tab->editor->breakpoints().back().enabled && bench_.debugView().breakpointRows() == 6 &&
                      bench_.currentSession().breakpoints["exceptions"].value("thrown", false));
            snap("breakpoints.png");

            bench_.commands().run("debug.debug");
            auto localValue = [&](const std::string& name) {
                for (const cm::Debugs::Row& row : debugs.rows())
                    if (row.variable.name == name && row.depth == 1)
                        return row.variable.value;
                return std::string();
            };
            waitFor([&] { return debugs.paused() && debugs.frame() >= 0 && !localValue("i").empty(); }, 120000);
            check("A conditional breakpoint stops at its hit: i is 2, after two logpoint lines",
                  debugs.paused() && debugs.location().second == 15 && localValue("i") == "2" &&
                      debugs.console().find("area of 1\n") != std::string::npos &&
                      debugs.console().find("area of 2\n") == std::string::npos);
            if (localValue("i") != "2")
                std::printf("       %s\n", debugs.console().c_str());
            // Removed while paused: the loop doesn't stop again
            bench_.debugView().onBreakpointRemove(cm::DebugView::lineKey(mainFile, 14));
            frames(1);
            int stops5 = debugs.stops();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.stops() > stops5 && debugs.paused() && debugs.frame() >= 0; }, 20000);
            check("A function breakpoint stops in check() when i is 1",
                  debugs.stopReason() == "function breakpoint" && !debugs.frames().empty() &&
                      debugs.frames()[0].name.rfind("check", 0) == 0 && debugs.location().second == 9);
            stops5 = debugs.stops();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.stops() > stops5 && debugs.paused() && debugs.frame() >= 0; }, 20000);
            check("A thrown exception stops the program, shown where it was thrown",
                  debugs.stopReason() == "exception" && debugs.location().first == mainFile && debugs.location().second == 9);
            const int sessions5 = debugs.sessions();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.sessions() > sessions5; }, 20000);
            check("A breakpoint turned off doesn't stop; the logpoint logged each time",
                  debugs.state() == cm::Debugs::State::Exited && debugs.console().find("total 20") != std::string::npos &&
                      debugs.console().find("area of 4\n") != std::string::npos);

            bench_.debugView().onBreakpointEnable("Xthrown", false);
            bench_.commands().run("debug.removeAllBreakpoints");
            bench_.debugView().showPane(cm::DebugView::Pane::Debugger);

            // Phase 5, part 3: looking at values. Paused in area() the first time: p is {0, 2}, a is 0
            tab = bench_.editors().find(mainFile);
            tab->editor->setCaret(tab->editor->buffer().lineStart(5));
            bench_.commands().run("debug.toggleBreakpoint");
            bench_.debugView().onAddWatch("p.y * 10");
            bench_.debugView().onAddWatch("no_such_name");
            frames(1);
            check("Watches are added, and the session keeps them",
                  debugs.watches().size() == 2 && bench_.currentSession().watches.size() == 2);
            auto watchRow = [&](int index) -> std::optional<cm::Debugs::Row> {
                for (const cm::Debugs::Row& row : debugs.rows())
                    if (row.watch == index)
                        return row;
                return std::nullopt;
            };
            bench_.commands().run("debug.debug");
            waitFor([&] {
                return debugs.paused() && watchRow(0) && !watchRow(0)->variable.value.empty() && watchRow(1) &&
                       !watchRow(1)->variable.value.empty() && !localValue("a").empty();
            }, 120000);
            check("Watches are evaluated at the stop, above the scopes; one that can't be says why",
                  debugs.paused() && debugs.location().second == 6 && debugs.rows().front().path == "Watches" &&
                      watchRow(0) && watchRow(0)->variable.value == "20" && watchRow(1) && watchRow(1)->variable.error);
            frames(2);
            auto valueOn = [&](std::size_t line) {
                for (const cm::EditorElement::LineValue& v : tab->editor->lineValues())
                    if (v.line == line)
                        return v.text;
                return std::string();
            };
            check("The frame's values show at the ends of their lines",
                  valueOn(3).rfind("p = {", 0) == 0 && valueOn(4).rfind("a = 0, p = {", 0) == 0 && valueOn(16).empty());
            if (valueOn(3).rfind("p = {", 0) != 0 || valueOn(4).rfind("a = 0, p = {", 0) != 0)
                for (const cm::EditorElement::LineValue& v : tab->editor->lineValues())
                    std::printf("       %zu: %s\n", v.line, v.text.c_str());
            snap("values.png");

            // Hover over p.y: its value, from the debugger
            const std::size_t yAt = tab->editor->buffer().lineStart(4) + tab->editor->buffer().lineText(4).rfind(".y") + 1;
            bench_.insight().hover(*tab, yAt);
            waitFor([&] { return bench_.insight().hoverText().find("p.y = 2") != std::string::npos; }, 10000);
            check("Hover shows the value of the expression under the mouse",
                  bench_.insight().hoverText().find("p.y = 2") != std::string::npos);
            if (bench_.insight().hoverText().find("p.y = 2") == std::string::npos)
                std::printf("       hover: %s\n", bench_.insight().hoverText().c_str());
            bench_.insight().hideHover();

            // Evaluate Expression, from the caret
            tab->editor->setCaret(tab->editor->buffer().lineStart(5) + 11); // on a in "return a;"
            bench_.commands().run("debug.evaluate");
            Rml::Element* evaluated = nullptr;
            Rml::Element* closeButton = nullptr;
            waitFor([&] {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementList found;
                    app_.context()->GetDocument(d)->GetElementsByClassName(found, "cm-evaluate-result");
                    if (!found.empty()) {
                        evaluated = found.front();
                        if (Rml::Element* actions = app_.context()->GetDocument(d)->GetElementById("tm-dialog-actions"))
                            closeButton = actions->GetNumChildren() > 1 ? actions->GetChild(1) : nullptr;
                    }
                }
                return evaluated && evaluated->GetInnerRML().find("= 0") != std::string::npos;
            }, 10000);
            check("Evaluate Expression evaluates what's at the caret",
                  evaluated && evaluated->GetInnerRML().find("= 0") != std::string::npos);
            snap("evaluate.png");
            if (closeButton)
                click(closeButton);
            frames(2);

            // Set a's value: area() returns it, so the total changes
            std::string aPath;
            for (const cm::Debugs::Row& row : debugs.rows())
                if (row.variable.name == "a" && row.depth == 1 && row.parent > 0)
                    aPath = row.path;
            std::string setError = "not called";
            debugs.setValue(aPath, "41", [&](const std::string& error) { setError = error; });
            waitFor([&] { return localValue("a") == "41"; }, 10000);
            check("Setting a variable's value changes it in the program", setError.empty() && localValue("a") == "41");
            bench_.commands().run("debug.toggleBreakpoint"); // the caret is on its line
            const int sessions6 = debugs.sessions();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.sessions() > sessions6; }, 20000);
            frames(1);
            check("The program goes on with the value set, and the values leave the editor",
                  debugs.console().find("total 61") != std::string::npos && tab->editor->lineValues().empty());

            bench_.debugView().onRemoveWatch(1);
            bench_.debugView().onRemoveWatch(0);
            frames(1);
            check("Watches can be removed", debugs.watches().empty() && bench_.currentSession().watches.empty());

            // Phase 5, part 4: getting places. A helper thread, then work() three times; with an argument, it goes on
            // working for a while, to attach to
            writeFile(mainFile, "#include <cstdio>\n"
                                "#include <cstring>\n"
                                "#include <thread>\n"
                                "#include <unistd.h>\n"
                                "#ifdef __linux__\n"
                                "#include <sys/prctl.h>\n"
                                "#endif\n"
                                "int work(int n) {\n"
                                "    int w = n * 2;\n"
                                "    return w;\n"
                                "}\n"
                                "int main(int argc, char** argv) {\n"
                                "#ifdef __linux__\n"
                                "    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);\n"
                                "#endif\n"
                                "    std::thread helper([] { for (int i = 0; i < 600; ++i) usleep(100000); });\n"
                                "    helper.detach();\n"
                                "    int total = 0;\n"
                                "    total += work(1);\n"
                                "    total += work(2);\n"
                                "    total += work(3);\n"
                                "    std::printf(\"total %d\\n\", total);\n"
                                "    for (int i = 0; argc > 1 && !std::strcmp(argv[1], \"wait\") && i < 600; ++i) {\n"
                                "        usleep(50000);\n"
                                "        total += work(i);\n"
                                "    }\n"
                                "    return 0;\n"
                                "}\n");
            tab = bench_.editors().find(mainFile);
            waitFor([&] { return tab && tab->editor->buffer().lineCount() >= 28; }, 10000);
            tab->editor->setCaret(tab->editor->buffer().lineStart(17));
            bench_.commands().run("debug.toggleBreakpoint");
            bench_.commands().run("debug.debug");
            waitFor([&] { return debugs.paused() && debugs.frame() >= 0 && debugs.threads().size() >= 2; }, 120000);
            frames(2);
            const int mainThread = debugs.thread();
            check("Paused with two threads, the choice of them shows",
                  debugs.paused() && debugs.location().second == 18 && debugs.threads().size() == 2 &&
                      bench_.debugView().threadChoiceShown() && bench_.debugView().threadChoices() == 2);
            int helperThread = 0;
            for (const cm::Debugs::Thread& t : debugs.threads())
                if (t.id != mainThread)
                    helperThread = t.id;
            bench_.debugView().onThread(helperThread);
            waitFor([&] { return debugs.thread() == helperThread && !debugs.frames().empty(); }, 10000);
            auto hasMain = [&] {
                for (const cm::Debugs::Frame& f : debugs.frames())
                    if (f.name == "main")
                        return true;
                return false;
            };
            check("Choosing the other thread shows its frames", debugs.thread() == helperThread && !debugs.frames().empty() && !hasMain());
            waitFor([&] { return !debugs.rows().empty(); }, 10000);
            frames(2);
            snap("threads.png");
            bench_.debugView().onThread(mainThread);
            waitFor([&] { return debugs.thread() == mainThread && !debugs.frames().empty(); }, 10000);
            check("And back", debugs.frames().size() >= 1 && debugs.frames()[0].name == "main" && debugs.location().second == 18);

            // Run to Cursor: on to work(3)'s line, past two calls
            tab->editor->setCaret(tab->editor->buffer().lineStart(20));
            int stops7 = debugs.stops();
            bench_.commands().run("debug.runToCursor");
            waitFor([&] { return debugs.stops() > stops7 && debugs.paused() && !localValue("total").empty(); }, 20000);
            check("Run to Cursor stops at the caret's line, and leaves no breakpoint there",
                  debugs.stopReason() == "cursor" && debugs.location().second == 21 && localValue("total") == "6" &&
                      !breakpoints.find(mainFile, 20) && tab->editor->breakpoints().size() == 1);
            if (debugs.location().second != 20 || localValue("total") != "6")
                std::printf("       %s at %d, total %s\n", debugs.stopReason().c_str(), debugs.location().second,
                            localValue("total").c_str());

            // Set Next Statement: back to work(1)'s line, which runs again
            tab->editor->setCaret(tab->editor->buffer().lineStart(18));
            stops7 = debugs.stops();
            bench_.commands().run("debug.setNextStatement");
            waitFor([&] { return debugs.stops() > stops7 && debugs.paused() && debugs.frame() >= 0; }, 20000);
            check("Set Next Statement moves the execution point without running what's between",
                  debugs.stopReason() == "goto" && debugs.location().second == 19 &&
                      tab->editor->executionLine() == 18);
            waitFor([&] { return !localValue("total").empty(); }, 10000);
            frames(2);
            snap("next-statement.png");
            stops7 = debugs.stops();
            bench_.commands().run("debug.stepOver");
            waitFor([&] { return debugs.stops() > stops7 && debugs.paused() && localValue("total") == "8"; }, 20000);
            check("Stepping from there runs that line again", debugs.location().second == 20 && localValue("total") == "8");
            const int sessions7 = debugs.sessions();
            bench_.commands().run("debug.resume");
            waitFor([&] { return debugs.sessions() > sessions7; }, 20000);
            check("The program ends with work(1) run twice", debugs.console().find("total 18") != std::string::npos);
            if (debugs.console().find("total 18") == std::string::npos)
                std::printf("       %s\n", debugs.console().c_str());
            bench_.commands().run("debug.removeAllBreakpoints");

            // Attach to the program, running with an argument so it waits
            fs::path executable;
            for (const cm::CMakeTarget& target : cmake.model().targets)
                if (target.name == "demo" && !target.artifacts.empty())
                    executable = target.artifacts.front();
            auto running = cm::Process::start({executable.string(), "wait"}, project_.string());
            std::string pid;
            waitFor([&] {
                for (const cm::ProcessInfo& p : cm::runningProcesses())
                    if (p.executable == executable)
                        pid = std::to_string(p.pid);
                return !pid.empty();
            }, 5000);
            bench_.attachToProcess();
            frames(2);
            const std::vector<cm::QuickItem> items = bench_.quickOpen().items();
            check("Attach to Process lists the project's program first",
                  bench_.quickOpen().isOpen() && !items.empty() && items[0].section == "This project's programs" &&
                      items[0].text == "demo  " + pid);
            // The screenshot shows only it: its id as the query
            bench_.quickOpen().close();
            bench_.attachToProcess(pid);
            frames(2);
            snap("attach.png");
            if (items.empty() || items[0].text != "demo  " + pid)
                for (std::size_t i = 0; i < items.size() && i < 3; ++i)
                    std::printf("       %s | %s (want %s)\n", items[i].section.c_str(), items[i].text.c_str(), pid.c_str());
            const bool restricted = cm::attachRestriction().find("is 1") == std::string::npos && !cm::attachRestriction().empty();
            if (restricted || items.empty() || !running) {
                std::printf("[skip] attaching isn't allowed here, or the program didn't start\n");
                bench_.quickOpen().close();
            } else {
                std::function<void()> choose = items[0].run;
                bench_.quickOpen().close();
                choose();
                waitFor([&] { return debugs.attached() && debugs.state() == cm::Debugs::State::Running; }, 20000);
                check("Attaching leaves the program running", debugs.attached() && debugs.state() == cm::Debugs::State::Running &&
                                                                   tools.visible("debug"));
                // A breakpoint set now stops it in work()
                tab->editor->setCaret(tab->editor->buffer().lineStart(8));
                bench_.commands().run("debug.toggleBreakpoint");
                waitFor([&] { return debugs.paused() && debugs.frame() >= 0; }, 20000);
                check("A breakpoint set while attached stops the program",
                      debugs.paused() && debugs.location().first == mainFile && debugs.location().second == 9);
                bench_.commands().run("debug.toggleBreakpoint");
                debugs.stop();
                frames(1);
                check("Stop detaches, and the program goes on",
                      !debugs.busy() && debugs.console().find("Detached from demo") != std::string::npos);
                running->terminate();
                check("It was still running", running->wait() == -1);
            }
            running.reset();

            // Phase 5, part 5: the debugger per toolchain, and CodeLLDB to download
            check("Download Debugger offers CodeLLDB, which isn't downloaded yet",
                  debugs.downloadable().rfind("CodeLLDB 1.12.3 (", 0) == 0 && bench_.commands().isEnabled("debug.downloadDebugger") &&
                      !bench_.commands().isEnabled("debug.cancelDownload"));
            // By toolchain, with no adapter asked for in the settings
            bench_.settings().set("debugger.adapter", "");
            check("GCC-built code gets gdb", debugs.findAdapter(cm::DebugToolchain::Gcc) &&
                                                 debugs.findAdapter(cm::DebugToolchain::Gcc)->id == "gdb");
            check("MSVC-built code never gets gdb",
                  !debugs.findAdapter(cm::DebugToolchain::Msvc) || debugs.findAdapter(cm::DebugToolchain::Msvc)->id != "gdb");
            bench_.settings().set("debugger.adapter", "codelldb");
            const int sessions8 = debugs.sessions();
            bench_.commands().run("debug.debug");
            frames(2);
            const std::string said = bench_.notifications().empty() ? "" : bench_.notifications().front().second;
            check("With CodeLLDB asked for and not there, Debug says so and offers the download",
                  debugs.sessions() == sessions8 && !debugs.busy() && said.find("No codelldb was found") != std::string::npos &&
                      said.find("Or download CodeLLDB 1.12.3") != std::string::npos);
            if (said.find("No codelldb was found") == std::string::npos)
                std::printf("       %s\n", said.c_str());
            bench_.settings().set("debugger.adapter", "gdb");
            tools.hide("debug");
            frames(1);
        }

        // Phase 6, part 1: the Terminal window
        {
            cm::TerminalView& terminal = bench_.terminalView();
            // A plain sh with a short prompt, so it's the same everywhere and the screenshot shows nobody's prompt
            terminal.shell = [] { return std::vector<std::string>{"sh"}; };
            terminal.environment = {{"PS1", "$ "}, {"ENV", ""}};
            withModifier(SDL_KMOD_LALT, [&] { key(SDLK_F12); });
            frames(2);
            cm::TerminalSession* session = terminal.session(terminal.current());
            const bool prompt = session && waitFor([&] { return session->screen().screenText().rfind("$", 0) == 0; }, 5000);
            check("Alt+F12 opens the Terminal with a shell in the project's folder, the keys going to it",
                  tools.visible("terminal") && terminal.count() == 1 && prompt && terminal.element()->IsPseudoClassSet("focus") &&
                      session->currentDirectory() == fs::canonical(project_));
            auto screen = [&] { return session ? session->screen().screenText() : std::string(); };
            text("echo hello-$((6*7))");
            key(SDLK_RETURN);
            check("What's typed runs in the shell", waitFor([&] { return screen().find("\nhello-42") != std::string::npos; }, 5000));
            text("printf '\\033[31mred\\033[0m %s\\n' src/main.cpp:1");
            key(SDLK_RETURN);
            const bool printed = waitFor([&] { return screen().find("red src/main.cpp:1\n") != std::string::npos; }, 5000);
            std::size_t redLine = 0;
            for (std::size_t i = 0; i < session->screen().lineCount(); ++i)
                if (session->screen().lineText(i).rfind("red src/main.cpp", 0) == 0)
                    redLine = i;
            const cm::TermLine colored = session->screen().line(redLine);
            check("Colors come through: ANSI red is the theme's", printed && colored.cells[0].fg.kind == cm::TermColor::Kind::Indexed &&
                                                                      colored.cells[0].fg.index == 1 &&
                                                                      colored.cells[4].fg.kind == cm::TermColor::Kind::Default);
            // Clicking the file reference opens it
            const int row = int(redLine - session->screen().scrollback());
            mouseMove(terminal.element()->cellCentre(row, 8));
            frames(1);
            const bool underlined = terminal.element()->IsClassSet("cm-terminal-link");
            mouseButton(true);
            mouseButton(false);
            frames(2);
            cm::EditorTab* opened = bench_.editors().active();
            check("A file:line in the output is a link that opens the file", underlined && opened &&
                                                                                 opened->path == fs::canonical(project_ / "src/main.cpp"));
            tools.show("terminal");
            frames(1);
            // Ctrl+C is the shell's interrupt, and Ctrl+P (Go to File elsewhere) its own too
            text("sleep 30");
            key(SDLK_RETURN);
            frames(5);
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_C); });
            text("echo after");
            key(SDLK_RETURN);
            check("Ctrl+C interrupts the program", waitFor([&] { return screen().find("\nafter") != std::string::npos; }, 3000));
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_P); });
            frames(1);
            check("Ctrl+P stays in the terminal: Go to File doesn't open", !bench_.quickOpen().isOpen());
            key(SDLK_ESCAPE); // and Escape too: the editor doesn't take the focus
            frames(1);
            check("Escape stays in the terminal", terminal.element()->IsPseudoClassSet("focus"));
            // Ctrl+U clears the line
            withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_U); });
            // A second tab, and exit closes it
            bench_.commands().run("terminal.newTab");
            frames(2);
            check("New Tab starts another shell", terminal.count() == 2 && terminal.current() == 1 &&
                                                       terminal.tabName(0) == "Local" && terminal.tabName(1) == "Local (2)");
            cm::TerminalSession* second = terminal.session(1);
            waitFor([&] { return second->screen().screenText().rfind("$", 0) == 0; }, 5000);
            text("exit");
            key(SDLK_RETURN);
            check("exit closes the tab", waitFor([&] { return terminal.count() == 1; }, 5000) && terminal.current() == 0);
            // Something to look at
            session = terminal.session(0);
            text("clear; printf '\\033[1;32mok\\033[0m  3 tests passed  \\033[33mwarn\\033[0m src/main.cpp:1  \\033[7m reverse \\033[0m\\n'; ls");
            key(SDLK_RETURN);
            waitFor([&] { return screen().find("CMakeLists.txt") != std::string::npos; }, 5000);
            tmui::dismissSnackbar(app_.context());
            frames(2);
            snap("terminal.png");
            // Alt+F12 in the focused terminal hides it
            withModifier(SDL_KMOD_LALT, [&] { key(SDLK_F12); });
            frames(1);
            check("Alt+F12 again hides it, the shell still there", !tools.visible("terminal") && terminal.count() == 1);
            terminal.closeAll();
        }

        // Phase 6, part 2: git status
        if (const std::string git = cm::findOnPath("git"); !git.empty()) {
            cm::Vcs& vcs = bench_.vcs();
            auto gitRun = [&](std::vector<std::string> args) {
                std::vector<std::string> all = {"-c", "user.name=CodeMan", "-c", "user.email=selftest@example.com"};
                all.insert(all.end(), args.begin(), args.end());
                return cm::runGit(git, project_, all, true).exitCode;
            };
            writeFile(project_ / ".gitignore", "build/\ncmake-build-*/\n");
            // Its own identity, so commits from the Commit window (and the pictures) show nobody's name
            const bool made = gitRun({"init", "-q", "-b", "main"}) == 0 && gitRun({"config", "user.name", "CodeMan"}) == 0 &&
                              gitRun({"config", "user.email", "selftest@example.com"}) == 0 && gitRun({"add", "."}) == 0 &&
                              gitRun({"commit", "-q", "-m", "first"}) == 0;
            // As opening the project does
            vcs.setRoot(project_);
            const int reads0 = vcs.reads();
            waitFor([&] { return vcs.reads() > reads0 || vcs.reads() > 0; }, 5000);
            frames(2);
            Rml::Element* branchName = document_->GetElementById("status-branch-name");
            check("A git project shows its branch in the status bar", made && vcs.active() && branchName &&
                                                                         branchName->GetInnerRML() == "main" &&
                                                                         !document_->GetElementById("status-branch")->IsClassSet("cm-hidden"));
            const fs::path mainFile = fs::canonical(project_ / "src/main.cpp");
            cm::EditorTab* tab = bench_.editors().open(mainFile);
            frames(2);
            check("An unchanged file has no change markers", tab && tab->editor->lineChanges().empty());
            // A line added at the top and one changed further down
            tab->editor->setCaret(0);
            tab->editor->insertText("// added\n");
            const std::size_t line9 = tab->editor->buffer().lineStart(9);
            tab->editor->setCaret(line9);
            tab->editor->insertText("/* changed */ ");
            const bool marked = waitFor([&] { return tab->editor->lineChanges().size() == 2; }, 5000);
            const auto& changes = tab->editor->lineChanges();
            check("Typing marks lines added and changed since the last commit, as it's typed",
                  marked && changes[0] == cm::LineChange{cm::LineChange::Kind::Added, 0, 1, 0, 0} &&
                      changes[1].kind == cm::LineChange::Kind::Modified && changes[1].line == 9);
            // Saved, git sees it: the tab's name and the tree color it
            bench_.commands().run("file.save");
            const bool modified = waitFor([&] { return vcs.changeOf(mainFile) == cm::GitChange::Modified; }, 5000);
            frames(2);
            Rml::ElementList names;
            tab->tab->GetElementsByClassName(names, "cm-tab-name");
            check("Saved, the file is modified in git: its tab is colored", modified && !names.empty() &&
                                                                              names[0]->IsClassSet("cm-vcs-modified"));
            writeFile(project_ / "src/untracked.cpp", "// new\n");
            const bool untracked = waitFor([&] { return vcs.changeOf(project_ / "src/untracked.cpp") == cm::GitChange::Untracked; }, 8000);
            check("A new file on disk shows as untracked", untracked);
            bench_.commands().run("project.reveal");
            frames(3);
            bool treeColored = false;
            Rml::ElementList rowsNames;
            document_->GetElementById("project-tree")->GetElementsByClassName(rowsNames, "cm-tree-name");
            for (Rml::Element* e : rowsNames)
                if (e->GetInnerRML() == "main.cpp" && e->IsClassSet("cm-vcs-modified"))
                    treeColored = true;
            check("The project tree colors files by their change", treeColored);
            // A deletion, for the picture
            tab->editor->setCaret(tab->editor->buffer().lineStart(17));
            bench_.commands().run("edit.deleteLine");
            check("Deleting a line marks where it was",
                  waitFor([&] { return tab->editor->lineChanges().size() == 3; }, 3000) &&
                      tab->editor->lineChanges()[2].kind == cm::LineChange::Kind::Deleted && tab->editor->lineChanges()[2].line == 17);
            tab->editor->setCaret(0);
            bench_.editors().focusActive();
            frames(3);
            snap("git-status.png");
            bench_.commands().run("file.save");
            // A commit made outside CodeMan (in the terminal, say) clears it all
            gitRun({"add", "."});
            gitRun({"commit", "-q", "-m", "second"});
            const bool committed = waitFor([&] { return vcs.changeOf(mainFile) == cm::GitChange::None && tab->editor->lineChanges().empty(); }, 8000);
            check("A commit made outside CodeMan clears the colors and the markers", committed);
            gitRun({"checkout", "-q", "-b", "feature"});
            check("Switching branches outside CodeMan shows in the status bar",
                  waitFor([&] { frames(1); return branchName->GetInnerRML() == "feature"; }, 8000));
            // A repository whose own config would run a command: git isn't run in it
            const std::string config = readFile(project_ / ".git/config");
            writeFile(project_ / ".git/config", config + "[filter \"x\"]\n\tclean = sh -c 'touch pwned'\n");
            vcs.setRoot(project_);
            frames(2);
            check("A repository whose config runs commands isn't read, and says why",
                  !vcs.active() && vcs.blocked() == "its own config runs commands (filter.x.clean); check .git/config" && document_->GetElementById("status-branch")->IsClassSet("cm-hidden"));

            writeFile(project_ / ".git/config", config);
            vcs.setRoot(project_);
            waitFor([&] { return vcs.reads() > 0; }, 5000);

            // Phase 6, part 3: the Commit window and the diff viewer
            cm::CommitView& commit = bench_.commitView();
            cm::DiffView& diff = bench_.diffView();
            using Group = cm::CommitView::Group;
            tab->editor->setCaret(tab->editor->buffer().lineStart(4));
            tab->editor->insertText("// part 3\n");
            bench_.commands().run("file.save");
            writeFile(project_ / "src/notes.txt", "notes\n");
            bench_.commands().run("view.toggleCommit");
            const bool listed = waitFor([&] { return commit.count(Group::Changes) == 1 && commit.count(Group::Unversioned) == 1; }, 8000);
            check("The Commit window lists changed and unversioned files", listed && commit.paths(Group::Changes)[0] == mainFile &&
                                                                               tools.visible("commit"));
            // The row's + stages it
            Rml::ElementList actions;
            document_->GetElementById("commit")->GetElementsByClassName(actions, "cm-commit-action");
            Rml::Element* stageMain = nullptr;
            for (Rml::Element* a : actions) {
                Rml::ElementList n;
                a->GetParentNode()->GetElementsByClassName(n, "cm-commit-name");
                if (!n.empty() && n[0]->GetInnerRML() == "main.cpp")
                    stageMain = a;
            }
            if (stageMain)
                click(stageMain);
            const bool staged = waitFor([&] { return commit.count(Group::Staged) == 1 && commit.count(Group::Changes) == 0; }, 8000);
            check("A row's + stages the file", stageMain && staged && commit.paths(Group::Staged)[0] == mainFile);
            check("Commit needs a message", !commit.canCommit());
            commit.setMessage("Part 3 from the Commit window\n\nWith a body.");
            check("With a message and something staged, Commit is on", commit.canCommit());
            frames(3);
            snap("commit.png");

            // Its diff: HEAD against what's staged
            bench_.showChangeDiff(mainFile, Group::Staged);
            const bool shown = waitFor([&] { return diff.visible(); }, 5000);
            frames(2);
            check("A staged file's diff shows HEAD against the staged text, side by side",
                  shown && !visible("editors") && diff.changes().size() == 1 && diff.changes()[0].kind == cm::LineChange::Kind::Added &&
                      diff.changes()[0].line == 4 && diff.left()->buffer().lineCount() + 1 == diff.right()->buffer().lineCount() &&
                      diff.right()->lineShades().size() == 1);
            snap("diff.png");
            diff.close();
            frames(1);
            check("Closing the diff brings the editors back", !diff.visible() && visible("editors"));

            // The editor's own text against HEAD, with two changes to step through
            tab->editor->setCaret(tab->editor->buffer().lineStart(14));
            tab->editor->insertText("// unsaved\n");
            bench_.commands().run("vcs.showDiff");
            waitFor([&] { return diff.visible(); }, 5000);
            frames(2);
            diff.right()->Focus();
            const int before = diff.current();
            key(SDLK_F7);
            const int after = diff.current();
            key(SDLK_ESCAPE);
            check("Show Diff compares the editor's text; F7 steps to the next change, Escape closes",
                  diff.changes().size() == 2 && before == 0 && after == 1 && !diff.visible());
            tab->editor->undo();
            bench_.commands().run("file.save");

            // Commit
            const int head0 = gitRun({"rev-parse", "-q", "--verify", "HEAD"});
            bench_.commitChanges(commit.message(), false);
            const bool committedHere = waitFor([&] { return commit.count(Group::Staged) == 0 && commit.message().empty(); }, 8000);
            check("Commit commits what's staged with the message, and clears the box",
                  head0 == 0 && committedHere &&
                      cm::runGit(git, project_, {"log", "-1", "--format=%B"}).out == "Part 3 from the Commit window\n\nWith a body.\n\n" &&
                      commit.count(Group::Unversioned) == 1);
            // Amend starts from the last message
            commit.setAmend(true);
            commit.onAmend(true);
            check("Amend fills in the last commit's message",
                  waitFor([&] { return commit.message() == "Part 3 from the Commit window\n\nWith a body."; }, 5000) && commit.canCommit());
            commit.setAmend(false);
            commit.setMessage({});

            // A hook that comes with the repository: asked first, and skipped if the user says so
            writeFile(project_ / ".git/hooks/pre-commit", "#!/bin/sh\ntouch hooked.txt\n");
            fs::permissions(project_ / ".git/hooks/pre-commit", fs::perms::owner_all, fs::perm_options::add);
            bench_.commitView().onStage({project_ / "src/notes.txt"});
            waitFor([&] { return commit.count(Group::Staged) == 1; }, 5000);
            bench_.commitChanges("Notes", false);
            frames(3);
            Rml::Element* without = nullptr;
            for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                Rml::ElementList buttons;
                app_.context()->GetDocument(d)->GetElementsByTagName(buttons, "tm-button");
                for (Rml::Element* b : buttons)
                    if (b->GetInnerRML().find("Commit Without Them") != std::string::npos)
                        without = b;
            }
            const bool asked = without != nullptr && commit.count(Group::Staged) == 1;
            if (without)
                click(without);
            const bool skipped = waitFor([&] { return commit.count(Group::Staged) == 0; }, 8000);
            check("A repository's own hook is asked about first, and Commit Without Them skips it",
                  asked && skipped && !fs::exists(project_ / "hooked.txt"));
            fs::remove(project_ / ".git/hooks/pre-commit");

            // Phase 6, part 4: the log, branches, blame, push and pull
            auto dialogButton = [&](const std::string& text) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementList buttons;
                    app_.context()->GetDocument(d)->GetElementsByTagName(buttons, "tm-button");
                    for (Rml::Element* b : buttons)
                        if (b->GetInnerRML().find(text) != std::string::npos && b->IsVisible())
                            return b;
                }
                return nullptr;
            };
            cm::GitLogView& log = bench_.gitLog();
            bench_.commands().run("view.toggleGit");
            const bool logged = waitFor([&] { return log.count() == 4; }, 8000);
            check("The Git window lists every commit, newest first",
                  tools.visible("git") && logged && log.selected() && log.selected()->subject == "Notes" &&
                      log.selected()->refs == std::vector<std::string>{"HEAD -> feature"});
            // The commit before: its files, and a file's diff
            log.focus();
            key(SDLK_DOWN);
            const bool detailed = waitFor([&] { return log.files().size() == 1; }, 5000);
            check("Selecting a commit shows the files it changed",
                  detailed && log.selected()->subject == "Part 3 from the Commit window" && log.files()[0].path == mainFile &&
                      log.files()[0].letter == 'M');
            frames(3);
            snap("log.png");
            log.onFileDiff(*log.selected(), log.files()[0]);
            const bool diffed = waitFor([&] { return diff.visible(); }, 5000);
            check("A changed file's diff is the commit against its parent",
                  diffed && diff.changes().size() == 1 && diff.changes()[0].kind == cm::LineChange::Kind::Added);
            diff.close();
            log.setFilter("second");
            check("The filter finds a commit by its subject", log.shown() == 1);
            log.setFilter("");

            // Blame in the gutter, following edits, and a click to its commit
            bench_.editors().open(mainFile);
            bench_.editors().focusActive();
            bench_.commands().run("vcs.annotate");
            const bool blamed = waitFor([&] { frames(1); return !tab->editor->annotations().empty(); }, 5000);
            const auto& notes = tab->editor->annotations();
            check("Annotate shows each line's date and author", blamed && notes.size() == tab->editor->buffer().lineCount() &&
                                                                   notes[0].rfind("20", 0) == 0 && notes[4].find("  ") != std::string::npos);
            tab->editor->setCaret(0);
            tab->editor->insertText("// not committed\n");
            frames(2);
            check("An edited line has no annotation, and the others move with the text",
                  tab->editor->annotations()[0].empty() && !tab->editor->annotations()[1].empty() &&
                      tab->editor->annotations().size() == tab->editor->buffer().lineCount());
            frames(2);
            snap("blame.png");
            tab->editor->undo();
            frames(2);
            // A click on an annotation shows its commit in the log
            const std::string second = cm::runGit(git, project_, {"rev-parse", "HEAD~2"}).out.substr(0, 40);
            bench_.showCommit(second);
            check("Showing a line's commit selects it in the Git window",
                  log.selected() && log.selected()->hash == second && log.selected()->subject == "second");
            bench_.commands().run("vcs.annotate");
            check("Annotate again takes the column away", tab->editor->annotations().empty());

            // Branches: a new one, and back through the popup
            bench_.createBranch("part4");
            check("New Branch makes the branch and switches to it",
                  waitFor([&] { frames(1); return branchName->GetInnerRML() == "part4"; }, 8000));
            bench_.commands().run("vcs.branches");
            waitFor([&] { return bench_.quickOpen().isOpen(); }, 5000);
            const auto& items = bench_.quickOpen().items();
            const auto mainItem = std::find_if(items.begin(), items.end(), [](const cm::QuickItem& i) { return i.text == "main"; });
            const bool listedBranches = bench_.quickOpen().title() == "Git Branches" && mainItem != items.end() &&
                                        std::any_of(items.begin(), items.end(), [](const cm::QuickItem& i) {
                                            return i.text == "part4" && i.detail == "current";
                                        });
            frames(2);
            snap("branches.png");
            if (mainItem != items.end())
                mainItem->run();
            bench_.quickOpen().close();
            check("The branches popup lists them, and switches to the one chosen",
                  listedBranches && waitFor([&] { frames(1); return branchName->GetInnerRML() == "main"; }, 8000));

            // Push to a remote, then someone else's commit: fetch, then pull
            const fs::path remote = project_.parent_path() / "remote.git";
            const fs::path other = project_.parent_path() / "other";
            cm::runGit(git, project_.parent_path(), {"init", "-q", "--bare", "-b", "main", remote.string()});
            gitRun({"remote", "add", "origin", remote.string()});
            bench_.commands().run("vcs.push");
            const bool pushed = waitFor([&] { return vcs.networking().empty() && vcs.status().upstream == "origin/main"; }, 15000);
            check("Push sends a branch with no upstream to origin, and tracks it", pushed);
            cm::runGit(git, project_.parent_path(), {"clone", "-q", remote.string(), other.string()}, true, std::nullopt, true);
            writeFile(other / "theirs.txt", "theirs\n");
            cm::runGit(git, other, {"add", "."});
            cm::runGit(git, other, {"-c", "user.name=Other", "-c", "user.email=other@example.com", "commit", "-q", "-m", "Theirs"});
            cm::runGit(git, other, {"push", "-q"}, true, std::nullopt, true);
            bench_.commands().run("vcs.fetch");
            const bool fetched = waitFor([&] { frames(1); return vcs.networking().empty() && vcs.status().behind == 1; }, 15000);
            check("Fetch shows the commit to pull in the status bar",
                  fetched && document_->GetElementById("status-sync")->GetInnerRML().find("arrow-down") != std::string::npos);
            // A pre-push hook is asked about; pull has none to ask about
            bench_.commands().run("vcs.pull");
            const bool pulled = waitFor([&] { return vcs.networking().empty() && vcs.status().behind == 0 && fs::exists(project_ / "theirs.txt"); }, 15000);
            check("Pull brings it in", pulled);
            writeFile(project_ / ".git/hooks/pre-push", "#!/bin/sh\ntouch pushed-hook.txt\n");
            fs::permissions(project_ / ".git/hooks/pre-push", fs::perms::owner_all, fs::perm_options::add);
            gitRun({"commit", "-q", "--allow-empty", "-m", "To push"});
            waitFor([&] { return vcs.status().ahead == 1; }, 8000);
            bench_.commands().run("vcs.push");
            frames(3);
            Rml::Element* pushWithout = dialogButton("Push Without Them");
            if (pushWithout)
                click(pushWithout);
            const bool pushedAgain = waitFor([&] { return vcs.networking().empty() && vcs.status().ahead == 0; }, 15000);
            check("A repository's pre-push hook is asked about, and Push Without Them skips it",
                  pushWithout && pushedAgain && !fs::exists(project_ / "pushed-hook.txt"));
            fs::remove(project_ / ".git/hooks/pre-push");
            tools.hide("git");
        } else {
            std::printf("       (no git: the git checks are skipped)\n");
        }

        // Phase 6, part 5: Go to Class and Symbol, and Recent Locations
        {
            const bool indexed = waitFor([&] { return !bench_.indexingSymbols() && bench_.symbols().size() > 0; }, 15000);
            bench_.gotoSymbol(true, "Point");
            frames(2);
            const auto& found = bench_.quickOpen().items();
            // There are two: lsp_demo.cpp has one too
            const auto inShapes = std::find_if(found.begin(), found.end(), [](const cm::QuickItem& i) {
                return i.text == "Point" && i.detail == "struct  ·  shapes  ·  src/shapes.cpp:3";
            });
            check("Go to Class finds a struct by name, with its namespace and file",
                  indexed && bench_.quickOpen().title() == "Go to Class" && found.size() == 2 && inShapes != found.end() &&
                      found[0].text == "Point" && found[1].text == "Point");
            snap("goto-class.png");
            if (inShapes != found.end())
                inShapes->run();
            bench_.quickOpen().close();
            cm::EditorTab* shapes = bench_.editors().active();
            check("Choosing it puts the caret on its name",
                  shapes && shapes->path.filename() == "shapes.cpp" && shapes->editor->caret() == shapes->editor->buffer().lineStart(2) + 7);
            bench_.gotoSymbol(false, "shapes::area");
            // A language server's answers come later: they mustn't bring in an area outside shapes
            for (int i = 0; i < 20; ++i) {
                frames(1);
                SDL_Delay(25);
            }
            frames(2);
            check("Go to Symbol finds a function by its container and name",
                  bench_.quickOpen().items().size() == 1 && bench_.quickOpen().items()[0].text == "area" &&
                      bench_.quickOpen().items()[0].detail == "function  ·  shapes  ·  src/shapes.cpp:7");
            bench_.quickOpen().close();
            check("Go to Class keeps to types", [&] {
                bench_.gotoSymbol(true, "area");
                frames(1);
                const bool none = std::none_of(bench_.quickOpen().items().begin(), bench_.quickOpen().items().end(),
                                               [](const cm::QuickItem& i) { return i.text == "area"; });
                bench_.quickOpen().close();
                return none;
            }());
            writeFile(project_ / "src/later.h", "#pragma once\nclass LaterAdded {};\n");
            check("A class in a file written later is found once it's on disk",
                  waitFor([&] { return !bench_.symbols().search("LaterAdded", true).empty(); }, 15000));
            bench_.commands().run("navigate.searchEverywhere");
            frames(1);
            bench_.quickOpen().close();
            bench_.searchEverywhere();
            frames(1);
            bench_.quickOpen().close();

            // Recent Locations: an edit in one file, a look at another
            const fs::path mainPath = fs::canonical(project_ / "src/main.cpp");
            cm::EditorTab* main = bench_.editors().open(mainPath);
            frames(2);
            main->editor->setCaret(main->editor->buffer().lineStart(2));
            main->editor->insertText("// recent\n");
            frames(2);
            bench_.openAtLine(fs::canonical(project_ / "src/shapes.cpp"), 8, "a");
            frames(2);
            bench_.openAtLine(fs::canonical(project_ / "src/lsp_demo.h"), 0, "");
            frames(2);
            bench_.commands().run("navigate.recentLocations");
            frames(2);
            const auto& places = bench_.quickOpen().items();
            // The newest first (where we are now isn't offered); the edit in main.cpp is where the caret was after it
            const bool listed = bench_.quickOpen().title() == "Recent Locations" && places.size() >= 2 &&
                                places[0].text == "double a = p.x;" && places[0].detail.rfind("src/shapes.cpp:9", 0) == 0 &&
                                places[1].detail == "src/main.cpp:4  ·  changed";
            check("Recent Locations lists the places visited and edited, newest first, with their code", listed);
            snap("recent-locations.png");
            bench_.commands().run("navigate.recentLocations");
            frames(2);
            const auto& changedPlaces = bench_.quickOpen().items();
            check("Again, it keeps to the changed places",
                  bench_.quickOpen().title() == "Recent Changed Locations" && !changedPlaces.empty() &&
                      std::all_of(changedPlaces.begin(), changedPlaces.end(),
                                  [](const cm::QuickItem& i) { return i.detail.find("changed") != std::string::npos; }));
            const auto mainPlace = std::find_if(changedPlaces.begin(), changedPlaces.end(), [](const cm::QuickItem& i) {
                return i.detail.rfind("src/main.cpp:4", 0) == 0;
            });
            if (mainPlace != changedPlaces.end())
                mainPlace->run();
            bench_.quickOpen().close();
            cm::EditorTab* back = bench_.editors().active();
            check("Choosing a place goes there", mainPlace != changedPlaces.end() && back && back->path == mainPath &&
                                                     back->editor->buffer().lineOf(back->editor->caret()) == 3);
            // A line added above a place moves it down
            back->editor->setCaret(0);
            back->editor->insertText("// one\n// two\n");
            const auto& list = bench_.recentLocationList();
            // The place at line 4 (index 3) is at index 5 now
            check("Places move with the lines above them",
                  std::any_of(list.begin(), list.end(), [&](const cm::Workbench::RecentLocation& l) {
                      return l.path == mainPath && l.line == 5;
                  }));
            back->editor->undo();
            back->editor->undo();
            bench_.commands().run("file.save");
        }

        // Phase 7, part 1: Java files, and the JDKs
        {
            const fs::path javaFile = project_ / "java/src/main/java/demo/Greeter.java";
            writeFile(javaFile, "package demo;\n"
                                "\n"
                                "import java.util.List;\n"
                                "\n"
                                "/** Says hello. */\n"
                                "public class Greeter {\n"
                                "    static final String PREFIX = \"Hello, \";\n"
                                "    private final List<String> names;\n"
                                "\n"
                                "    public Greeter(List<String> names) {\n"
                                "        this.names = names;\n"
                                "    }\n"
                                "\n"
                                "    @Override\n"
                                "    public String toString() {\n"
                                "        return PREFIX + String.join(\", \", names);\n"
                                "    }\n"
                                "\n"
                                "    public static void main(String[] args) {\n"
                                "        System.out.println(new Greeter(List.of(args)));\n"
                                "    }\n"
                                "}\n");
            cm::StructureView& outline = bench_.structure();
            tools.show("structure", false);
            bench_.openAt(javaFile, 0, 0);
            frames(2);
            cm::EditorTab* java = bench_.editors().active();
            const bool parsed = java && waitFor([&] { return java->editor->syntax() && java->editor->syntax()->hasTree() &&
                                                             !java->editor->syntax()->parsing(); }, 5000);
            std::string kinds;
            if (parsed)
                for (const char* what : {"package", "Greeter {", "PREFIX", "toString", "\"Hello", "@Override"}) {
                    const std::size_t at = java->editor->buffer().text().find(what) + (what[0] == '@' ? 1 : 0);
                    std::string kind;
                    for (const cm::HighlightSpan& span : java->editor->syntax()->highlights(java->editor->buffer(), at, at + 1))
                        if (span.start <= at && at < span.end)
                            kind = java->editor->syntax()->kinds()[span.kind];
                    kinds += kind + ",";
                }
            check("A .java file is Java, highlighted from its tree",
                  java && java->language == "Java" && kinds == "keyword,type,constant,function.method,string,attribute,");
            waitFor([&] { return outline.itemCount() == 6; }, 3000);
            check("Structure lists the class, its fields, constructor and methods",
                  outline.itemCount() == 6 && outline.items()[0].name == "Greeter" && outline.items()[0].kind == "class" &&
                      outline.items()[1].name == "PREFIX" && outline.items()[4].name == "toString");
            frames(2);
            snap("java.png");
            tools.hide("structure");
            check("Go to Class finds a Java class", waitFor([&] { return !bench_.symbols().search("Greeter", true).empty(); }, 15000) &&
                                                         bench_.symbols().search("Greeter", true)[0].symbol->file ==
                                                             "java/src/main/java/demo/Greeter.java");
            // The JDK it's for, in the status bar, and the popup to choose one
            frames(2);
            const cm::Jdk* jdk = bench_.projectJdk();
            const std::string jdkText = document_->GetElementById("status-jdk")->GetInnerRML();
            check("The status bar says the project's JDK for a Java file",
                  jdk ? jdkText == (jdk->compiler ? "JDK " : "JRE ") + std::to_string(jdk->feature) : jdkText == "No JDK");
            bench_.commands().run("java.chooseJdk");
            frames(2);
            const auto& choices = bench_.quickOpen().items();
            check("Project JDK lists the JDKs found, the project's marked",
                  bench_.quickOpen().title() == "Project JDK" &&
                      (bench_.jdks().empty() ? !choices.empty() && !choices[0].enabled
                                             : std::count_if(choices.begin(), choices.end(), [](const cm::QuickItem& i) {
                                                   return i.section == "JDKs";
                                               }) == std::ptrdiff_t(bench_.jdks().size()) &&
                                                   std::any_of(choices.begin(), choices.end(), [](const cm::QuickItem& i) {
                                                       return i.detail.rfind("picked", 0) == 0;
                                                   })));
            snap("jdks.png");
            if (bench_.jdks().size() > 1) {
                // Choosing another sticks
                const cm::Jdk other = bench_.jdks().back();
                auto chosen = std::find_if(choices.begin(), choices.end(), [&](const cm::QuickItem& i) { return i.text == other.name(); });
                if (chosen != choices.end())
                    chosen->run();
                bench_.quickOpen().close();
                check("Choosing a JDK makes it the project's", bench_.projectJdk() && bench_.projectJdk()->home == other.home);
                bench_.setProjectJdk({});
            }
            bench_.quickOpen().close();

#ifndef _WIN32
            // Tools included, part 2: JDKs downloaded from the Disco API; here a folder standing in for it, and a fake JDK
            if (!cm::findOnPath("tar").empty()) {
                const fs::path disco = project_.parent_path() / "disco";
                const fs::path jdkSrc = project_.parent_path() / "fake-jdk";
                writeFile(jdkSrc / "jdk-21.0.99+1/release", "JAVA_VERSION=\"21.0.99\"\nIMPLEMENTOR=\"Eclipse Adoptium\"\n");
                writeFile(jdkSrc / "jdk-21.0.99+1/bin/java", "#!/bin/sh\n");
                writeFile(jdkSrc / "jdk-21.0.99+1/bin/javac", "#!/bin/sh\n");
                const fs::path archive = disco / "jdk.tar.gz";
                fs::create_directories(disco / "ids");
                auto tar = cm::Process::start({"tar", "-czf", archive.string(), "-C", jdkSrc.string(), "jdk-21.0.99+1"});
                const bool packed = tar && tar->wait() == 0;
                const cm::JdkPlatform platform = cm::JdkPlatform::current();
                writeFile(disco / "distributions",
                          R"({"result":[{"name":"Zulu","api_parameter":"zulu","maintained":true,"build_of_openjdk":true},)"
                          R"({"name":"Temurin","api_parameter":"temurin","maintained":true,"build_of_openjdk":true}]})");
                auto pkg = [&](const std::string& id, int major, const std::string& version, const char* support) {
                    return R"({"id":")" + id + R"(","archive_type":")" + platform.archives[0] +
                           R"(","distribution":"temurin","major_version":)" + std::to_string(major) + R"(,"java_version":")" +
                           version + R"(","term_of_support":")" + support + R"(","operating_system":")" + platform.os +
                           R"(","lib_c_type":")" + (platform.libc.empty() ? "c_std_lib" : platform.libc) +
                           R"(","architecture":")" + platform.arch +
                           R"(","package_type":"jdk","javafx_bundled":false,"directly_downloadable":true,"filename":"jdk","size":)" +
                           std::to_string(packed ? fs::file_size(archive) : 0) + "}";
                };
                writeFile(disco / "packages", R"({"result":[)" + pkg("p25", 25, "25.0.1+8", "sts") + "," +
                                                  pkg("p21", 21, "21.0.99+1", "lts") + "]}");
                writeFile(disco / "ids/p21", R"({"result":[{"direct_download_uri":")" +
                                                 cm::LspClient::fileUri(archive.string()) + R"(","checksum":")" +
                                                 cm::sha256File(archive).value_or("") +
                                                 R"(","checksum_type":"sha256","checksum_uri":""}]})");
                bench_.setJdkSource(cm::LspClient::fileUri(disco.string()), true);

                bench_.commands().run("java.chooseJdk");
                frames(2);
                auto findItem = [&](const std::string& text) -> const cm::QuickItem* {
                    for (const cm::QuickItem& i : bench_.quickOpen().items())
                        if (i.text == text)
                            return &i;
                    return nullptr;
                };
                const cm::QuickItem* download = findItem("Download a JDK…");
                check("Project JDK offers to download one", packed && download && download->enabled);
                if (download)
                    download->run();
                waitFor([&] { return bench_.quickOpen().title() == "Download a JDK"; }, 5000);
                frames(2);
                const auto& distributions = bench_.quickOpen().items();
                check("Download a JDK lists the distributions, Temurin first",
                      distributions.size() == 2 && distributions[0].text == "Temurin" && distributions[1].text == "Zulu");
                if (!distributions.empty())
                    distributions[0].run();
                waitFor([&] { return bench_.quickOpen().title() == "Download Temurin"; }, 5000);
                frames(2);
                const auto& versions = bench_.quickOpen().items();
                check("Then its versions, long-term support first",
                      versions.size() == 2 && versions[0].text == "Temurin 21" && versions[0].section == "Long-term support" &&
                          versions[1].text == "Temurin 25");
                if (!versions.empty())
                    versions[0].run();
                bench_.quickOpen().close();
                const bool started = bench_.downloadingJdk();
                frames(1);
                waitFor([&] { return !bench_.downloadingJdk(); }, 15000);
                const fs::path home = bench_.jdkDownloadFolder() / "temurin-21.0.99+1";
                const cm::Jdk* now = bench_.projectJdk();
                std::error_code ec;
                const bool there = fs::is_directory(home, ec);
                check("It downloads, checks and unpacks it, and it's the project's JDK",
                      started && there && now && now->home == fs::canonical(home, ec) && now->source == "CodeMan" && now->compiler);
                if (!there && !bench_.notifications().empty())
                    std::printf("       %s\n", bench_.notifications()[0].second.c_str());
                snap("jdk-download.png");

                // Something needs a JDK that isn't there: with tools.download "automatic", Temurin downloads by itself
                bench_.settings().set("tools.download", "automatic");
                bench_.needJdkForTest(99);
                const bool automatic = bench_.downloadingJdk();
                waitFor([&] { return !bench_.downloadingJdk(); }, 15000);
                const auto& notes = bench_.notifications();
                check("A JDK that's needed downloads by itself (here there's no Java 99, which it says)",
                      automatic && !notes.empty() &&
                          notes[0].second.find("Couldn't download Temurin 99: there's no temurin 99") != std::string::npos);
                bench_.settings().set("tools.download", "ask");

                // Leave the machine's JDKs as they were for what follows
                bench_.setProjectJdk({});
                fs::remove_all(bench_.jdkDownloadFolder());
                bench_.commands().run("java.chooseJdk");
                bench_.quickOpen().close();
                bench_.setJdkSource(cm::disco::defaultBase(), false);
            }
#endif

            // Phase 7, part 2: JDT LS, when there's one to run (a download, or CODEMAN_TEST_JDTLS: its launcher jar)
            const cm::LanguageServerDef* jdtls = cm::packRegistry().server("jdtls");
            std::string jar = std::getenv("CODEMAN_TEST_JDTLS") ? std::getenv("CODEMAN_TEST_JDTLS") : "";
            if (jar.empty() && jdtls && jdtls->download) {
                const fs::path installed = userDataDir() / "servers" / "jdtls" / jdtls->download->version / jdtls->download->program;
                if (fs::is_regular_file(installed))
                    jar = installed.string();
            }
            const bool java21 = cm::pickJdk(bench_.jdks(), {}, 21) != nullptr;
            check("The Java pack names JDT LS, run on Java 21 or newer, and a pinned download for every platform",
                  jdtls && jdtls->java == 21 && jdtls->download && jdtls->vars.count("config") == 1 &&
                      jdtls->download->program.rfind(".jar") == jdtls->download->program.size() - 4);
            if (jar.empty() || !java21) {
                std::printf("[skip] JDT LS or a Java 21 isn't here, so the JDT LS checks didn't run\n");
            } else {
                bench_.settings().set("lsp.jdtls.path", jar);
                writeFile(javaFile.parent_path() / "Broken.java", "package demo;\n"
                                                                  "\n"
                                                                  "class Broken {\n"
                                                                  "    int count() {\n"
                                                                  "        String s = 42;\n"
                                                                  "        return new Greeter(java.util.List.of()).toString().length();\n"
                                                                  "    }\n"
                                                                  "}\n");
                const fs::path broken = fs::canonical(javaFile.parent_path() / "Broken.java");
                auto& servers = bench_.languageServers();
                auto jdtlsCommand = [&] {
                    for (const auto& st : servers.statuses())
                        if (st.id == "jdtls" && st.state == cm::LanguageServers::State::Ready)
                            return st.command;
                    return std::vector<std::string>();
                };
                auto has = [](const std::vector<std::string>& command, const std::string& text) {
                    return std::any_of(command.begin(), command.end(), [&](const std::string& a) { return a.find(text) != std::string::npos; });
                };
                // Untrusted (this project was trusted for CMake earlier, so the servers are told otherwise here):
                // the syntax-only server, which reads no classpath and builds nothing
                servers.setTrusted(false);
                bench_.openAt(broken, 0, 0);
                frames(2);
                const bool syntaxReady = waitFor([&] { return !jdtlsCommand().empty(); }, 120000);
                const auto syntaxCommand = jdtlsCommand();
                waitFor([&] { return false; }, 8000);
                const bool noTypes = servers.diagnostics().count(broken) == 0 ||
                                     std::none_of(servers.diagnostics().at(broken).begin(), servers.diagnostics().at(broken).end(),
                                                  [](const cm::Diagnostic& d) { return d.message.find("Type mismatch") != std::string::npos; });
                check("Untrusted, JDT LS runs as its syntax-only server: no classpath, no build, no type errors",
                      syntaxReady && has(syntaxCommand, "-Dsyntaxserver=true") && has(syntaxCommand, "config_ss_") &&
                          has(syntaxCommand, "/syntax/workspace") && noTypes);
                // Trusted: it starts again as the full server
                servers.setTrusted(true);
                // A first start imports the JDK's classes: give it time
                const bool reported = waitFor([&] {
                    return servers.diagnostics().count(broken) != 0 && !servers.diagnostics().at(broken).empty() &&
                           servers.diagnostics().at(broken)[0].message.find("Type mismatch") != std::string::npos;
                }, 180000);
                // Exactly the one error: the package is right, as its source folder was worked out from it
                std::string first;
                std::size_t count = 0;
                if (reported) {
                    count = servers.diagnostics().at(broken).size();
                    first = count ? servers.diagnostics().at(broken)[0].message : "";
                }
                const std::vector<std::string> command = jdtlsCommand();
                const auto data = std::find(command.begin(), command.end(), "-data");
                check("JDT LS starts on a Java 21+, with its workspace in CodeMan's data folder, not the project's",
                      !command.empty() && !has(command, "syntaxserver") && data != command.end() && data + 1 != command.end() &&
                          (data + 1)->find(project_.string()) == std::string::npos &&
                          std::any_of(command.begin(), command.end(), [](const std::string& a) {
                              return a.rfind("-Dosgi.sharedConfiguration.area=", 0) == 0 && a.find("/../") == std::string::npos &&
                                     a.find("config_ss") == std::string::npos;
                          }));
                check("JDT LS reports a type error in a Java file, and nothing about its package",
                      reported && count == 1 && first.find("Type mismatch") != std::string::npos);
                frames(3);
                snap("jdtls.png");
                // Go to Definition into the other file
                cm::EditorTab* brokenTab = bench_.editors().find(broken);
                const std::size_t at = brokenTab->editor->buffer().text().find("Greeter(") + 2;
                brokenTab->editor->setCaret(at);
                bench_.commands().run("navigate.declaration");
                const bool went = waitFor([&] {
                    return bench_.editors().active() && bench_.editors().active()->path.filename() == "Greeter.java";
                }, 20000);
                check("Go to Declaration goes to the class in its own file", went);

                // Phase 7, part 4: running and debugging, through java-debug (CODEMAN_TEST_JAVA_DEBUG: its plugin jar)
                const char* javaDebug = std::getenv("CODEMAN_TEST_JAVA_DEBUG");
                std::string debugJar = javaDebug ? javaDebug : "";
                if (const cm::DebugAdapterDef* plugin = cm::packRegistry().debugAdapter("java-debug"); debugJar.empty() && plugin && plugin->download) {
                    const fs::path installed = userDataDir() / "servers" / "java-debug" / plugin->download->version / plugin->download->program;
                    if (fs::is_regular_file(installed))
                        debugJar = installed.string();
                }
                if (debugJar.empty()) {
                    std::printf("[skip] java-debug isn't here, so running and debugging Java didn't run\n");
                } else {
                    // No compile errors, so it can run
                    writeFile(broken, "package demo;\n\nclass Broken {\n}\n");
                    bench_.editors().reload(*bench_.editors().find(broken));
                    bench_.settings().set("lsp.jdtls.bundles", nlohmann::json::array({debugJar}));
                    cm::Runs& runs = bench_.runs();
                    const bool found = waitFor([&] {
                        const cm::RunConfiguration* c = runs.find("Greeter");
                        return c && c->mainClass == "demo.Greeter";
                    }, 180000);
                    check("JDT LS with java-debug finds the main class, and it's a run configuration", found);
                    if (found) {
                        std::vector<cm::RunConfiguration> configs = runs.configurations();
                        for (cm::RunConfiguration& c : configs)
                            if (c.name == "Greeter")
                                c.arguments = "World Moon";
                        runs.setConfigurations(configs);
                        runs.select("Greeter");
                        const int before = runs.runs();
                        bench_.commands().run("run.run");
                        const bool ran = waitFor([&] { return runs.runs() > before; }, 120000);
                        check("Run compiles it in JDT LS and runs it on its classpath",
                              ran && runs.exitCode() == 0 && runs.output().find("Hello, World, Moon") != std::string::npos);
                        if (runs.output().find("Hello, World, Moon") == std::string::npos)
                            std::printf("       %s\n", runs.output().c_str());

                        // Debug: stop in toString, then go on to the end
                        cm::Debugs& debugs = bench_.debugs();
                        cm::EditorTab* greeter = bench_.editors().open(fs::canonical(javaFile));
                        greeter->editor->setCaret(greeter->editor->buffer().lineStart(15));
                        bench_.commands().run("debug.toggleBreakpoint");
                        bench_.commands().run("debug.debug");
                        const bool stopped = waitFor([&] { return debugs.paused() && debugs.frame() >= 0 && !debugs.rows().empty(); }, 120000);
                        const auto [file, line] = debugs.location();
                        check("Debug stops at a breakpoint in Java, with the frame's variables",
                              stopped && file == fs::canonical(javaFile) && line == 16 && !debugs.frames().empty() &&
                                  debugs.frames()[0].name.find("toString") != std::string::npos);
                        if (!stopped)
                            std::printf("       state %d\n%s\n", int(debugs.state()), debugs.console().c_str());
                        frames(3);
                        snap("java-debug.png");
                        const int sessions = debugs.sessions();
                        bench_.commands().run("debug.resume");
                        waitFor([&] { return debugs.sessions() > sessions; }, 30000);
                        check("Resume runs the Java program to its end, its output in the console",
                              debugs.state() == cm::Debugs::State::Exited && debugs.console().find("Hello, World, Moon") != std::string::npos);
                        greeter->editor->setCaret(greeter->editor->buffer().lineStart(15));
                        bench_.commands().run("debug.toggleBreakpoint");
                    }
                    bench_.settings().set("lsp.jdtls.bundles", nlohmann::json::array());
                }
                bench_.settings().set("lsp.jdtls.path", "");
            }
            bench_.editors().closeAll();

#ifndef _WIN32
            // Phase 7, part 3: Gradle and Maven, with stand-ins for gradlew and mvnw that print what the real ones would
            {
                const bool trusted = bench_.projectTrusted();
                writeFile(project_ / "settings.gradle.kts", "rootProject.name = \"demo\"\ninclude(\"app\")\n");
                writeFile(project_ / "app/build.gradle.kts", "java { toolchain { languageVersion = JavaLanguageVersion.of(21) } }\n");
                writeFile(project_ / "gradlew",
                          "#!/bin/sh\n"
                          "case \"$*\" in\n"
                          "*test*) echo \"args: $*\"; mkdir -p build/test-results/test\n"
                          "   cat > build/test-results/test/TEST-demo.GreeterTest.xml <<'XML'\n"
                          "<testsuite name=\"demo.GreeterTest\" tests=\"2\">\n"
                          "<testcase name=\"greetsOne()\" classname=\"demo.GreeterTest\" time=\"0.01\"/>\n"
                          "<testcase name=\"greetsTwo()\" classname=\"demo.GreeterTest\" time=\"0.02\">"
                          "<failure message=\"expected: &lt;2&gt; but was: &lt;1&gt;\">AssertionFailedError\n"
                          "\tat demo.GreeterTest.greetsTwo(GreeterTest.java:9)</failure></testcase>\n"
                          "</testsuite>\n"
                          "XML\n"
                          "   echo '2 tests completed, 1 failed'; exit 1 ;;\n"
                          "*tasks*) printf '%s\\n' '> Task :tasks' '' 'Build tasks' '-----------' "
                          "'build - Assembles and tests this project.' 'clean - Deletes the build directory.' "
                          "'app:compileJava - Compiles main Java source.' 'app:test - Runs the test suite.' '' "
                          "'Verification tasks' '------------------' 'check - Runs all checks.' '' 'BUILD SUCCESSFUL in 1s' ;;\n"
                          "*) echo \"JAVA_HOME=$JAVA_HOME\"; echo \"args: $*\"; echo '> Task :app:compileJava FAILED'\n"
                          "   echo \"$PWD/java/src/main/java/demo/Broken.java:5: error: incompatible types: int cannot be converted to String\"\n"
                          "   echo 'BUILD FAILED in 2s'; exit 1 ;;\n"
                          "esac\n");
                fs::permissions(project_ / "gradlew", fs::perms::owner_all, fs::perm_options::add);
                bench_.reloadJavaBuild();
                frames(2); // the Gradle window is offered from the next frame
                tools.show("javabuild", false);
                const bool listed = waitFor([&] { return !bench_.gradleTasksLoading() && !bench_.javaBuildView().items().empty() &&
                                                         bench_.javaBuildView().items()[0].group == "Build tasks"; }, 10000);
                const auto& items = bench_.javaBuildView().items();
                check("A Gradle build is found, with its wrapper, module and Java release, and its tasks listed by group",
                      trusted && bench_.javaBuild().kind == cm::JavaBuildKind::Gradle && !bench_.javaBuild().wrapper.empty() &&
                          bench_.javaBuild().modules.size() == 1 && bench_.javaBuild().javaRelease == 21 && listed &&
                          items.size() == 3 && items[0].name == "build" && items[2].name == "check" &&
                          items[2].group == "Verification tasks");
                frames(2);
                snap("gradle.png");
                // Run a task: its output in the Build window, its compiler error a problem, on the JDK for Java 21
                const int runs0 = bench_.builds().runs();
                bench_.javaBuildView().onRun("build");
                const bool ran = waitFor([&] { return bench_.builds().runs() > runs0; }, 10000);
                const auto& problems = bench_.builds().problems();
                const cm::Jdk* jdk21 = cm::pickJdk(bench_.jdks(), {}, 21);
                const std::string javaHome = std::string("JAVA_HOME=") + (jdk21 && bench_.projectJdk() && bench_.projectJdk()->feature >= 21
                                                                              ? bench_.projectJdk()->home.string() : jdk21 ? jdk21->home.string() : "");
                check("Running a Gradle task shows its output and makes javac's error a problem",
                      ran && bench_.builds().state() == cm::Builds::State::Failed && problems.size() == 1 &&
                          problems[0].file.filename() == "Broken.java" && problems[0].line == 5 &&
                          bench_.builds().output().find("args: --console=plain build") != std::string::npos &&
                          (!jdk21 || bench_.builds().output().find(javaHome) != std::string::npos));
                // A double click on a task runs it, and it's what the top bar's Run runs next
                {
                    frames(2);
                    Rml::Element* clean = nullptr;
                    Rml::ElementList rows;
                    if (Rml::Element* view = document_->GetElementById("javabuild"))
                        view->QuerySelectorAll(rows, ".cm-commit-row");
                    for (Rml::Element* r : rows)
                        if (r->GetInnerRML().find(">clean<") != std::string::npos)
                            clean = r;
                    const int before = bench_.builds().runs();
                    if (clean) {
                        waitFor([] { return false; }, 600);
                        mouseMove(centre(clean));
                        mouseButton(true);
                        mouseButton(false);
                        frames(1);
                        mouseButton(true);
                        mouseButton(false);
                        frames(2);
                    }
                    const bool cleaned = waitFor([&] { return bench_.builds().runs() > before; }, 10000);
                    check("A double click on a Gradle task runs it",
                          clean && cleaned && bench_.builds().output().find("args: --console=plain clean") != std::string::npos);
                    const cm::Workbench::JavaRunChoice choice = bench_.javaRunChoice();
                    const auto choices = bench_.javaRunChoices();
                    check("The task run last is the one Run runs, first in the top bar's menu",
                          choice.task && choice.name == "clean" && choice.module.empty() && !choices.empty() &&
                              choices.front() == choice);
                    const int again = bench_.builds().runs();
                    bench_.runJavaChoice();
                    check("Run in the top bar runs it again", waitFor([&] { return bench_.builds().runs() > again; }, 10000) &&
                                                                  bench_.builds().output().find("args: --console=plain clean") != std::string::npos);
                }
                // In a module: its own tasks
                tools.spec("javabuild")->setView("app");
                frames(1);
                const auto& moduleItems = bench_.javaBuildView().items();
                check("A module's view lists its own tasks", moduleItems.size() == 2 && moduleItems[0].name == "compileJava");
                const int runs1 = bench_.builds().runs();
                bench_.runJavaGoals({"test"});
                waitFor([&] { return bench_.builds().runs() > runs1; }, 10000);
                check("A task run in a module is that module's", bench_.builds().output().find("args: --console=plain :app:test") != std::string::npos);
                tools.spec("javabuild")->setView("Gradle");
                // Phase 7, part 4: JUnit through the build, its reports in the Tests window
                const int runs3 = bench_.builds().runs();
                bench_.runJavaTests({});
                const bool tested = waitFor([&] { return bench_.builds().runs() > runs3 && !bench_.tests().items().empty(); }, 10000);
                const auto& results = bench_.tests().items();
                check("Run All Tests in a Gradle project runs its tests and reads their JUnit reports",
                      tested && results.size() == 2 && results[0].info.name == "GreeterTest.greetsOne()" &&
                          results[0].status == cm::TestStatus::Passed && results[1].status == cm::TestStatus::Failed &&
                          results[1].detail == "expected: <2> but was: <1>" && !results[1].output.empty() &&
                          tools.visible("tests"));
                frames(2);
                snap("junit.png");
                const int runs4 = bench_.builds().runs();
                bench_.runJavaTests(bench_.tests().failed());
                waitFor([&] { return bench_.builds().runs() > runs4; }, 10000);
                check("Rerun Failed runs the failed test alone",
                      bench_.builds().output().find("args: --console=plain test --tests demo.GreeterTest.greetsTwo") != std::string::npos);
                tools.hide("tests");
                fs::remove_all(project_ / "build");

                // Maven, with a mvnw
                for (const char* f : {"settings.gradle.kts", "app/build.gradle.kts", "gradlew"})
                    fs::remove(project_ / f);
                writeFile(project_ / "pom.xml", "<project><properties><maven.compiler.release>17</maven.compiler.release></properties></project>\n");
                writeFile(project_ / "mvnw", "#!/bin/sh\necho \"args: $*\"\n"
                                             "echo \"[ERROR] $PWD/java/src/main/java/demo/Broken.java:[5,20] incompatible types\"\n"
                                             "echo '[INFO] BUILD FAILURE'\nexit 1\n");
                fs::permissions(project_ / "mvnw", fs::perms::owner_all, fs::perm_options::add);
                bench_.reloadJavaBuild();
                frames(2);
                const auto& phases = bench_.javaBuildView().items();
                check("A Maven build lists its lifecycle", bench_.javaBuild().kind == cm::JavaBuildKind::Maven &&
                                                              tools.spec("javabuild")->title == "Maven" && phases.size() == 7 &&
                                                              phases[0].name == "clean" && phases[4].name == "package");
                snap("maven.png");
                const int runs2 = bench_.builds().runs();
                bench_.runJavaGoals({"package"});
                waitFor([&] { return bench_.builds().runs() > runs2; }, 10000);
                check("A Maven phase runs in batch mode, and its compiler errors are problems",
                      bench_.builds().output().find("args: -B -ntp package") != std::string::npos &&
                          bench_.builds().problems().size() == 1 && bench_.builds().problems()[0].column == 20);
                // Tools included, part 3: with no mvnw and no mvn, Maven downloads (a stand-in for the java pack's)
                fs::remove(project_ / "mvnw");
                {
                    const fs::path zip = project_.parent_path() / "fake-maven.zip";
                    cm::writeZip(zip, {{"apache-maven-0.1/bin/mvn", "#!/bin/sh\necho \"fake mvn: $*\"\n"}});
                    const std::string sum = cm::sha256File(zip).value_or("");
                    cm::packRegistry().addPack(
                        R"({ "id": "selftest-maven", "buildTools": [{ "id": "maven", "name": "Maven", "download": {
                            "version": "0.1", "program": "apache-maven-0.1/bin/mvn", "files": { "any": { "url": ")" +
                            cm::LspClient::fileUri(zip.string()) + R"(", "sha256": ")" + sum + R"(" }}}}]})",
                        [](const std::string&) { return std::nullopt; }, "self-test");
                }
                const bool noMaven = cm::findOnPath("mvn").empty();
                bench_.settings().set("tools.download", "ask");
                bench_.reloadJavaBuild();
                frames(2);
                check("A Maven build with no mvnw offers to download Maven",
                      !noMaven || (!bench_.downloadingBuildTool() &&
                                   bench_.javaBuildView().note().find("Maven wasn't found") != std::string::npos &&
                                   bench_.javaBuildView().action() == "Download"));
                bench_.settings().set("tools.download", "automatic");
                bench_.reloadJavaBuild();
                const bool fetching = bench_.downloadingBuildTool();
                waitFor([&] { return !bench_.downloadingBuildTool(); }, 15000);
                const int runsMaven = bench_.builds().runs();
                bench_.runJavaGoals({"package"});
                waitFor([&] { return bench_.builds().runs() > runsMaven; }, 10000);
                check("With tools.download automatic it downloads by itself, and the build runs with it",
                      !noMaven || (fetching && bench_.builds().output().find("fake mvn: -B -ntp package") != std::string::npos));
                bench_.settings().set("tools.download", "ask");
                fs::remove(project_ / "pom.xml");
                bench_.reloadJavaBuild();
                tools.hide("javabuild");
                tools.hide("build");
            }
#endif
            // Phase 7, part 4: a real Gradle (CODEMAN_TEST_GRADLE: its program), listing tasks and running JUnit 5 tests
            if (const char* gradle = std::getenv("CODEMAN_TEST_GRADLE"); !gradle) {
                std::printf("[skip] CODEMAN_TEST_GRADLE isn't set, so the real Gradle checks didn't run\n");
            } else {
                bench_.settings().set("gradle.path", gradle);
                writeFile(project_ / "settings.gradle.kts", "rootProject.name = \"demo\"\n");
                writeFile(project_ / "build.gradle.kts",
                          "plugins { java }\n"
                          "repositories { mavenCentral() }\n"
                          "dependencies {\n"
                          "    testImplementation(\"org.junit.jupiter:junit-jupiter:5.11.4\")\n"
                          "    testRuntimeOnly(\"org.junit.platform:junit-platform-launcher\")\n"
                          "}\n"
                          "sourceSets {\n"
                          "    main { java.setSrcDirs(listOf(\"java/src/main/java\")) }\n"
                          "    test { java.setSrcDirs(listOf(\"java/src/test/java\")) }\n"
                          "}\n"
                          "tasks.test { useJUnitPlatform() }\n");
                writeFile(project_ / "java/src/main/java/demo/Broken.java", "package demo;\n\nclass Broken {\n}\n");
                writeFile(project_ / "java/src/test/java/demo/GreeterTest.java",
                          "package demo;\n\n"
                          "import static org.junit.jupiter.api.Assertions.assertEquals;\n\n"
                          "import java.util.List;\n"
                          "import org.junit.jupiter.api.Test;\n\n"
                          "class GreeterTest {\n"
                          "    @Test\n"
                          "    void greetsOne() {\n"
                          "        assertEquals(\"Hello, A\", new Greeter(List.of(\"A\")).toString());\n"
                          "    }\n\n"
                          "    @Test\n"
                          "    void greetsTwo() {\n"
                          "        assertEquals(\"Hello, A and B\", new Greeter(List.of(\"A\", \"B\")).toString());\n"
                          "    }\n"
                          "}\n");
                bench_.reloadJavaBuild();
                const bool listed = waitFor([&] { return !bench_.gradleTasksLoading(); }, 300000);
                const auto& tasks = bench_.javaBuildView().items();
                auto hasTask = [&](const std::string& name, const std::string& group) {
                    return std::any_of(tasks.begin(), tasks.end(), [&](const cm::JavaBuildView::Item& i) {
                        return i.name == name && i.group == group;
                    });
                };
                check("A real Gradle lists the project's tasks by group",
                      listed && bench_.javaBuild().kind == cm::JavaBuildKind::Gradle && hasTask("build", "Build tasks") &&
                          hasTask("test", "Verification tasks") && hasTask("compileJava", "Other tasks"));
                if (!hasTask("build", "Build tasks"))
                    std::printf("       %s\n", bench_.javaBuildView().note().c_str());
                const int before = bench_.builds().runs();
                bench_.runJavaTests({});
                const bool tested = waitFor([&] { return bench_.builds().runs() > before; }, 600000);
                const auto& results = bench_.tests().items();
                const auto two = std::find_if(results.begin(), results.end(), [](const cm::Tests::Item& i) {
                    return i.info.name == "GreeterTest.greetsTwo()";
                });
                check("A real Gradle runs JUnit 5 tests, and its reports fill the Tests window",
                      tested && results.size() == 2 && two != results.end() && two->status == cm::TestStatus::Failed &&
                          two->detail.find("expected: <Hello, A and B> but was: <Hello, A, B>") != std::string::npos &&
                          two->info.file.filename() == "GreeterTest.java");
                if (results.size() != 2)
                    std::printf("       %s\n", bench_.builds().output().c_str());
                frames(2);
                snap("gradle-junit.png");
                const int again = bench_.builds().runs();
                bench_.runJavaTests(bench_.tests().failed());
                waitFor([&] { return bench_.builds().runs() > again; }, 300000);
                check("A real Gradle reruns only the failed test",
                      bench_.tests().items().size() == 1 && bench_.tests().items()[0].info.name == "GreeterTest.greetsTwo()");
                for (const char* f : {"settings.gradle.kts", "build.gradle.kts"})
                    fs::remove(project_ / f);
                fs::remove_all(project_ / "java/src/test");
                fs::remove_all(project_ / "build");
                fs::remove_all(project_ / ".gradle");
                bench_.settings().set("gradle.path", "");
                bench_.reloadJavaBuild();
                tools.hide("tests");
                tools.hide("javabuild");
            }

            // Phase 7, part 5: Kotlin
            const fs::path ktFile = project_ / "kotlin/src/main/kotlin/demo/Main.kt";
            writeFile(ktFile, "package demo\n"
                              "\n"
                              "/** Says hello. */\n"
                              "data class Greeting(val name: String) {\n"
                              "    fun text(): String = \"Hello, $name\"\n"
                              "}\n"
                              "\n"
                              "fun main() {\n"
                              "    val count: String = 42\n"
                              "    println(Greeting(\"Kotlin\").text())\n"
                              "}\n");
            tools.show("structure", false);
            bench_.openAt(ktFile, 0, 0);
            frames(2);
            cm::EditorTab* kt = bench_.editors().active();
            const bool ktParsed = kt && waitFor([&] { return kt->editor->syntax() && kt->editor->syntax()->hasTree() &&
                                                              !kt->editor->syntax()->parsing(); }, 5000);
            std::string ktKinds;
            if (ktParsed)
                for (const char* what : {"package", "Greeting(", "text()", "\"Hello", "String = 42"}) {
                    const std::size_t at = kt->editor->buffer().text().find(what);
                    std::string kind;
                    for (const cm::HighlightSpan& span : kt->editor->syntax()->highlights(kt->editor->buffer(), at, at + 1))
                        if (span.start <= at && at < span.end)
                            kind = kt->editor->syntax()->kinds()[span.kind];
                    ktKinds += kind + ",";
                }
            check("A .kt file is Kotlin, highlighted from its tree",
                  kt && kt->language == "Kotlin" && ktKinds == "keyword,type,function,string,type.builtin,");
            waitFor([&] { return bench_.structure().itemCount() == 4; }, 3000);
            check("Structure lists the Kotlin class, its property, its method and the function",
                  bench_.structure().itemCount() == 4 && bench_.structure().items()[0].name == "Greeting" &&
                      bench_.structure().items()[3].name == "main");
            frames(2);
            snap("kotlin.png");
            tools.hide("structure");

            // kotlin-lsp, when it's here (CODEMAN_TEST_KOTLIN_LSP: its intellij-server). It reads Gradle projects, so
            // the project gets a Kotlin build; Gradle downloads the Kotlin plugin the first time
            if (const char* kotlinLsp = std::getenv("CODEMAN_TEST_KOTLIN_LSP"); !kotlinLsp) {
                std::printf("[skip] CODEMAN_TEST_KOTLIN_LSP isn't set, so the kotlin-lsp checks didn't run\n");
            } else {
                writeFile(project_ / "settings.gradle.kts", "rootProject.name = \"demo\"\n");
                writeFile(project_ / "build.gradle.kts", "plugins { kotlin(\"jvm\") version \"2.2.21\" }\n"
                                                         "repositories { mavenCentral() }\n"
                                                         "sourceSets { main { kotlin.srcDir(\"kotlin/src/main/kotlin\") } }\n");
                auto& servers = bench_.languageServers();
                const fs::path ktPath = fs::canonical(ktFile);
                auto kotlinState = [&] {
                    for (const auto& st : servers.statuses())
                        if (st.id == "kotlin-lsp")
                            return int(st.state);
                    return -1;
                };
                // Untrusted, it waits: it would run Gradle
                servers.setTrusted(false);
                bench_.settings().set("lsp.kotlin-lsp.path", kotlinLsp);
                bench_.editors().closeAll();
                bench_.openAt(ktPath, 0, 0);
                frames(3);
                check("Untrusted, kotlin-lsp waits: it runs the project's Gradle build",
                      kotlinState() == int(cm::LanguageServers::State::Stopped) && servers.diagnostics().count(ktPath) == 0);
                servers.setTrusted(true);
                const bool pulled = waitFor([&] {
                    if (!servers.diagnostics().count(ktPath))
                        return false;
                    for (const cm::Diagnostic& d : servers.diagnostics().at(ktPath))
                        if (d.message.find("expected 'String', actual 'Int'") != std::string::npos)
                            return true;
                    return false;
                }, 400000);
                check("Trusted, kotlin-lsp reads the Gradle project and its diagnostics are pulled", pulled);
                if (!pulled)
                    for (const auto& st : servers.statuses())
                        if (st.id == "kotlin-lsp")
                            std::printf("       state %d: %s %s\n", int(st.state), st.detail.c_str(), st.progress.c_str());
                frames(3);
                snap("kotlin-lsp.png");

                // Phase 7, part 6: a mixed project. Kotlin calls Java, which calls Kotlin, in one Gradle build, run and
                // debugged through kotlin-lsp's debugger. Both compile for Java 21, which Kotlin 2.2 can target
                bench_.editors().closeAll();
                writeFile(project_ / "build.gradle.kts",
                          "plugins { kotlin(\"jvm\") version \"2.2.21\" }\n"
                          "repositories { mavenCentral() }\n"
                          "sourceSets { main { kotlin.srcDir(\"kotlin/src/main/kotlin\"); java.srcDir(\"kotlin/src/main/java\") } }\n"
                          "java { sourceCompatibility = JavaVersion.VERSION_21; targetCompatibility = JavaVersion.VERSION_21 }\n"
                          "kotlin { compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_21) } }\n");
                writeFile(ktFile, "package demo\n"
                                  "\n"
                                  "fun main(args: Array<String>) {\n"
                                  "    val text = Hello(\"Kotlin\").greet()\n"
                                  "    println(text + \" \" + Shout.loud(args.joinToString()))\n"
                                  "}\n");
                const fs::path shoutFile = ktFile.parent_path() / "Shout.kt";
                writeFile(shoutFile, "package demo\n"
                                     "\n"
                                     "object Shout {\n"
                                     "    @JvmStatic\n"
                                     "    fun loud(s: String): String {\n"
                                     "        return s.uppercase()\n"
                                     "    }\n"
                                     "}\n");
                const fs::path helloFile = project_ / "kotlin/src/main/java/demo/Hello.java";
                const std::string hello = "package demo;\n"
                                          "\n"
                                          "public class Hello {\n"
                                          "    private final String name;\n"
                                          "\n"
                                          "    public Hello(String name) {\n"
                                          "        this.name = name;\n"
                                          "    }\n"
                                          "\n"
                                          "    public String greet() {\n"
                                          "        return \"Hello, \" + name + Shout.loud(\"!\");\n"
                                          "    }\n"
                                          "}\n";
                writeFile(helloFile, hello);
                cm::Runs& runs = bench_.runs();
                const bool kotlinMain = waitFor([&] {
                    const cm::RunConfiguration* c = runs.find("MainKt");
                    return c && c->mainClass == "demo.MainKt" && c->kotlin() && bench_.hasKotlin();
                }, 30000);
                check("A Kotlin file's main function is a run configuration (demo.MainKt)", kotlinMain);
                if (kotlinMain) {
                    std::vector<cm::RunConfiguration> configs = runs.configurations();
                    for (cm::RunConfiguration& c : configs)
                        if (c.name == "MainKt")
                            c.arguments = "a b";
                    runs.setConfigurations(configs);
                    runs.select("MainKt");
                    const int before = runs.runs();
                    bench_.commands().run("run.run");
                    const bool ran = waitFor([&] { return runs.runs() > before; }, 400000);
                    check("Run builds it with Gradle through kotlin-lsp and runs it: Kotlin calls Java calls Kotlin",
                          ran && runs.exitCode() == 0 && runs.output().find("Hello, Kotlin! A, B") != std::string::npos);
                    if (runs.output().find("Hello, Kotlin! A, B") == std::string::npos)
                        std::printf("       %s\n", runs.output().c_str());

                    // Debug: a breakpoint in each Kotlin file; the second stop's caller is Java
                    cm::Debugs& debugs = bench_.debugs();
                    const fs::path mainPath = fs::canonical(ktFile), shoutPath = fs::canonical(shoutFile);
                    auto toggle = [&](const fs::path& path, std::size_t line) {
                        cm::EditorTab* tab = bench_.editors().open(path);
                        tab->editor->setCaret(tab->editor->buffer().lineStart(line));
                        bench_.commands().run("debug.toggleBreakpoint");
                    };
                    toggle(shoutPath, 5);
                    toggle(mainPath, 3);
                    bench_.commands().run("debug.debug");
                    const bool first = waitFor([&] { return debugs.paused() && debugs.frame() >= 0; }, 400000);
                    const auto [file1, line1] = debugs.location();
                    check("Debug stops at a breakpoint in a Kotlin file", first && file1 == mainPath && line1 == 4 &&
                                                                              debugs.frames()[0].name.find("MainKt.main") != std::string::npos);
                    if (!first) {
                        std::printf("       state %d\n%s\n", int(debugs.state()), debugs.console().c_str());
                        for (const auto& st : servers.statuses())
                            std::printf("       %s: state %d, progress '%s', %s\n", st.id.c_str(), int(st.state), st.progress.c_str(), st.detail.c_str());
                        for (std::size_t i = 0; i < bench_.notifications().size() && i < 5; ++i)
                            std::printf("       note: %s\n", bench_.notifications()[i].second.c_str());
                    }
                    bench_.commands().run("debug.resume");
                    const bool second = waitFor([&] {
                        return debugs.paused() && debugs.location().first == shoutPath && !debugs.rows().empty();
                    }, 60000);
                    const auto [file2, line2] = debugs.location();
                    check("Resumed, it stops in Kotlin called from Java, with each frame's own file",
                          second && line2 == 6 && debugs.frames().size() >= 3 &&
                              debugs.frames()[1].file == fs::canonical(helloFile) && debugs.frames()[2].file == mainPath &&
                              !debugs.rows().empty());
                    auto explain = [&] {
                        const auto [file, line] = debugs.location();
                        std::printf("       state %d at %s:%d\n", int(debugs.state()), file.string().c_str(), line);
                        for (const auto& f : debugs.frames())
                            std::printf("       frame %s %s:%d\n", f.name.c_str(), f.file.string().c_str(), f.line);
                        std::printf("%s\n", debugs.console().c_str());
                    };
                    if (!(second && line2 == 6 && debugs.frames().size() >= 3 &&
                          debugs.frames()[1].file == fs::canonical(helloFile) && debugs.frames()[2].file == mainPath))
                        explain();
                    waitFor([&] { return !debugs.rows().empty() && debugs.rows().size() > 1; }, 10000);
                    frames(3);
                    snap("kotlin-debug.png");
                    // Both taken away while paused
                    toggle(shoutPath, 5);
                    toggle(mainPath, 3);
                    const int sessions = debugs.sessions();
                    bench_.commands().run("debug.resume");
                    waitFor([&] { return debugs.sessions() > sessions; }, 60000);
                    check("With the breakpoints taken away, Resume runs the Kotlin program to its end, its output in the console",
                          debugs.state() == cm::Debugs::State::Exited && debugs.console().find("Hello, Kotlin! A, B") != std::string::npos);
                    if (debugs.state() != cm::Debugs::State::Exited || debugs.console().find("Hello, Kotlin! A, B") == std::string::npos)
                        explain();
                }

                // JDT LS in the mixed project: Java code that uses Kotlin resolves it once it's compiled (the run did)
                const char* gradle = std::getenv("CODEMAN_TEST_GRADLE");
                std::string jdtlsJar = std::getenv("CODEMAN_TEST_JDTLS") ? std::getenv("CODEMAN_TEST_JDTLS") : "";
                if (const cm::LanguageServerDef* jdtls = cm::packRegistry().server("jdtls"); jdtlsJar.empty() && jdtls && jdtls->download) {
                    const fs::path installed = userDataDir() / "servers" / "jdtls" / jdtls->download->version / jdtls->download->program;
                    if (fs::is_regular_file(installed))
                        jdtlsJar = installed.string();
                }
                if (!gradle || jdtlsJar.empty() || !cm::pickJdk(bench_.jdks(), {}, 21)) {
                    std::printf("[skip] JDT LS, a Java 21 or CODEMAN_TEST_GRADLE isn't here, so JDT LS in a mixed project didn't run\n");
                } else {
                    // An error of its own, so there are diagnostics to wait for
                    writeFile(helloFile, std::string(hello).insert(hello.find("        return"), "        int bad = \"s\";\n"));
                    bench_.settings().set("gradle.path", gradle);
                    bench_.settings().set("lsp.jdtls.path", jdtlsJar);
                    const fs::path helloPath = fs::canonical(helloFile);
                    bench_.openAt(helloPath, 0, 0);
                    std::vector<std::string> messages;
                    const bool diagnosed = waitFor([&] {
                        messages.clear();
                        if (servers.diagnostics().count(helloPath))
                            for (const cm::Diagnostic& d : servers.diagnostics().at(helloPath))
                                messages.push_back(d.message);
                        return !messages.empty();
                    }, 300000);
                    check("JDT LS imports the mixed Gradle build and resolves the Kotlin class Java uses",
                          diagnosed && messages.size() == 1 && messages[0].find("String to int") != std::string::npos);
                    for (const std::string& m : messages)
                        std::printf("       %s\n", m.c_str());
                    bench_.settings().set("lsp.jdtls.path", "");
                    bench_.settings().set("gradle.path", "");
                }
                bench_.editors().closeAll();
                fs::remove(shoutFile);
                fs::remove_all(project_ / "kotlin/src/main/java");
                bench_.settings().set("lsp.kotlin-lsp.path", "");
                bench_.editors().closeAll();
                for (const char* f : {"settings.gradle.kts", "build.gradle.kts"})
                    fs::remove(project_ / f);
                fs::remove_all(project_ / "build");
                fs::remove_all(project_ / ".gradle");
                fs::remove_all(project_ / ".kotlin");
            }
        }

        // Settings apply as they change
        bench_.settings().set("theme.dark", false);
        frames(2);
        check("A setting changes the theme", !app_.theme().settings().dark);
        snap("light.png");
        tools.moveTo("find", cm::Dock::Bottom);
        tools.show("project", false);
        frames(2);
        snap("islands-light.png");
        bench_.settings().set("theme.dark", true);
        frames(1);

        // Tools included, part 4: File > New Project, last because it leaves the sample project
        {
            // In a document that's shown: a closed dialog's lingers, hidden, until it's unloaded
            auto anywhere = [&](const char* id) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d)
                    if (Rml::ElementDocument* document = app_.context()->GetDocument(d); document->IsVisible())
                        if (Rml::Element* e = document->GetElementById(id))
                            return e;
                return nullptr;
            };
            auto dialogButton = [&](const std::string& text) -> Rml::Element* {
                for (int d = 0; d < app_.context()->GetNumDocuments(); ++d) {
                    Rml::ElementList buttons;
                    app_.context()->GetDocument(d)->QuerySelectorAll(buttons, ".tm-dialog tm-button");
                    for (Rml::Element* b : buttons)
                        if (b->GetInnerRML().find(text) != std::string::npos && b->IsVisible())
                            return b;
                }
                return nullptr;
            };
            const fs::path where = project_.parent_path() / "new-projects";
            bench_.commands().run("file.newProject");
            frames(3);
            Rml::Element* jvm = anywhere("new-project-jvm");
            check("New Project opens its dialog, C++ first: no package or JDK to ask for",
                  anywhere("new-project") && anywhere("new-project-name") && jvm && jvm->IsClassSet("cm-hidden") &&
                      tmui::Segmented(anywhere("new-project-build")).value() == "cmake");
            // Java: Gradle or Maven, a package and a JDK
            if (Rml::Element* language = anywhere("new-project-language")) {
                Rml::Dictionary parameters;
                parameters["value"] = "java";
                tmui::Segmented(language).setValue("java"); // as a click would
                language->DispatchEvent("change", parameters);
            }
            frames(3);
            Rml::Element* build = anywhere("new-project-build");
            check("Java asks for Gradle or Maven, a package and a JDK",
                  jvm && !jvm->IsClassSet("cm-hidden") && build && build->GetInnerRML().find("Maven") != std::string::npos &&
                      anywhere("new-project-jdk"));
            snap("new-project.png");
            // Back to C++, made with the dialog's own Create
            if (Rml::Element* language = anywhere("new-project-language")) {
                Rml::Dictionary parameters;
                parameters["value"] = "cpp";
                tmui::Segmented(language).setValue("cpp"); // as a click would
                language->DispatchEvent("change", parameters);
            }
            if (Rml::Element* name = anywhere("new-project-name"))
                tmui::TextField(name).setValue("bad name");
            if (Rml::Element* location = anywhere("new-project-location"))
                tmui::TextField(location).setValue(where.string());
            frames(2);
            if (Rml::Element* create = dialogButton("Create"))
                create->Click();
            frames(2);
            check("A name that can't be a folder's is refused, in the dialog",
                  bench_.newProjectOpen() && !fs::exists(where / "bad name"));
            if (Rml::Element* name = anywhere("new-project-name"))
                tmui::TextField(name).setValue("hello-cpp");
            frames(1);
            if (Rml::Element* create = dialogButton("Create"))
                create->Click();
            // The dialog goes once it's faded out
            waitFor([&] { return !bench_.newProjectOpen(); }, 3000);
            frames(1);
            const cm::EditorTab* tab = bench_.editors().active();
            std::error_code same;
            const bool opened = fs::equivalent(bench_.root(), where / "hello-cpp", same);
            const bool shown = tab && fs::equivalent(tab->path, where / "hello-cpp/src/main.cpp", same);
            check("Create writes a CMake project, opens it trusted, and shows its main.cpp",
                  !bench_.newProjectOpen() && opened && bench_.projectTrusted() &&
                      fs::is_regular_file(where / "hello-cpp/CMakeLists.txt") && shown);
            if (!opened || !shown || bench_.newProjectOpen())
                std::printf("       dialog %d, root %s, tab %s\n", int(bench_.newProjectOpen()),
                            bench_.root().string().c_str(), tab ? tab->path.string().c_str() : "none");
            snap("new-project-cpp.png");

            // Kotlin with Gradle: the wrapper comes from the java pack's Gradle (here a stand-in, "downloaded")
            const cm::Jdk* jdk = cm::pickJdk(bench_.jdks(), {}, 17);
            if (!jdk || !jdk->compiler) {
                std::printf("[skip] no JDK 17 or newer, so the Kotlin project checks didn't run\n");
            } else {
                const fs::path zip = project_.parent_path() / "fake-gradle.zip";
                cm::writeZip(zip, {{"gradle-0.1/bin/gradle",
                                    "#!/bin/sh\n[ \"$1\" = wrapper ] || exit 1\n[ -f settings.gradle.kts ] || exit 2\n"
                                    "mkdir -p gradle/wrapper && echo x > gradle/wrapper/gradle-wrapper.properties\n"
                                    "printf '#!/bin/sh\\n' > gradlew && chmod +x gradlew && echo x > gradlew.bat\n"}});
                cm::packRegistry().addPack(
                    R"({ "id": "selftest-gradle", "buildTools": [{ "id": "gradle", "name": "Gradle", "download": {
                        "version": "0.1", "program": "gradle-0.1/bin/gradle", "files": { "any": { "url": ")" +
                        cm::LspClient::fileUri(zip.string()) + R"(", "sha256": ")" + cm::sha256File(zip).value_or("") +
                        R"(" }}}}]})",
                    [](const std::string&) { return std::nullopt; }, "self-test");
                bench_.settings().set("lsp.kotlin-lsp.enabled", false);
                bench_.settings().set("tools.download", "automatic");
                cm::NewProject kotlin;
                kotlin.language = cm::NewProjectLanguage::Kotlin;
                kotlin.build = cm::NewProjectBuild::Gradle;
                kotlin.name = "hello-kotlin";
                kotlin.location = where;
                kotlin.package = "demo.app";
                kotlin.javaRelease = jdk->feature;
                std::string error;
                const fs::path home = jdk->home;
                const bool made = bench_.createNewProject(kotlin, home, error);
                waitFor([&] { return !bench_.wrapperPending(); }, 20000);
                frames(2);
                check("A Kotlin project gets its JDK, and a Gradle wrapper from the java pack's Gradle",
                      made && bench_.projectJdk() && bench_.projectJdk()->home == home &&
                          fs::is_regular_file(where / "hello-kotlin/gradlew") &&
                          fs::is_regular_file(where / "hello-kotlin/gradle/wrapper/gradle-wrapper.properties") &&
                          !fs::exists(where / "hello-kotlin/.codeman-wrapper") && !bench_.javaBuild().wrapper.empty() &&
                          bench_.editors().active() && bench_.editors().active()->path.filename() == "Main.kt");
                if (!made)
                    std::printf("       %s\n", error.c_str());
                bench_.settings().set("tools.download", "ask");
                bench_.settings().set("lsp.kotlin-lsp.enabled", true);
            }
        }

        return finish();
    }

private:
    int finish()
    {
        std::printf("\n%d of %d checks passed\n", passed_, total_);
        return passed_ == total_ ? 0 : 1;
    }

    void check(const char* name, bool ok)
    {
        ++total_;
        passed_ += ok ? 1 : 0;
        std::printf("[%s] %s\n", ok ? "pass" : "FAIL", name);
    }

    bool visible(const char* id)
    {
        Rml::Element* element = document_->GetElementById(id);
        return element && !element->IsClassSet("cm-hidden");
    }

    bool focused(const char* id)
    {
        Rml::Element* element = document_->GetElementById(id);
        return element && element->IsPseudoClassSet("focus");
    }

    void frames(int count)
    {
        for (int i = 0; i < count; ++i) {
            app_.frame({.wait = false, .forceRender = true});
            bench_.afterFrame();
        }
    }

    bool waitFor(const std::function<bool()>& done, int ms)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            frames(1);
            SDL_Delay(10);
        }
        return done();
    }

    void snap(const char* name)
    {
        if (dir_.empty())
            return;
        app_.frame({.wait = false, .forceRender = true, .screenshot = (fs::path(dir_) / name).string()});
    }

    SDL_Window* window() const { return app_.window().sdlWindow(); }

    Rml::Element* stripeButton(const char* tool)
    {
        for (const char* group : {"stripe-left-top", "stripe-left-bottom", "stripe-right-top"}) {
            Rml::Element* g = document_->GetElementById(group);
            for (int i = 0; i < g->GetNumChildren(); ++i)
                if (const Rml::Variant* id = g->GetChild(i)->GetAttribute("data-tool"); id && id->Get<Rml::String>() == tool)
                    return g->GetChild(i);
        }
        return nullptr;
    }
    static std::string parentId(Rml::Element* element)
    {
        return element && element->GetParentNode() ? element->GetParentNode()->GetId() : "";
    }
    static Rml::Vector2f centre(Rml::Element* element)
    {
        return element->GetAbsoluteOffset(Rml::BoxArea::Border) + element->GetBox().GetSize(Rml::BoxArea::Border) * 0.5f;
    }
    // The mouse, in the document's pixels; SDL takes window points
    void mouseMove(Rml::Vector2f at)
    {
        mouse_ = at / SDL_GetWindowPixelDensity(window());
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(window());
        event.motion.x = mouse_.x;
        event.motion.y = mouse_.y;
        SDL_PushEvent(&event);
        frames(1);
    }
    void mouseButton(bool down, Uint8 button = SDL_BUTTON_LEFT)
    {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = SDL_GetWindowID(window());
        event.button.button = button;
        event.button.down = down;
        event.button.clicks = 1;
        event.button.x = mouse_.x;
        event.button.y = mouse_.y;
        SDL_PushEvent(&event);
        frames(1);
    }
    void click(Rml::Element* element)
    {
        if (!element)
            return;
        mouseMove(centre(element));
        mouseButton(true);
        mouseButton(false);
    }
    void drag(Rml::Element* element, Rml::Vector2f to)
    {
        if (!element)
            return;
        const Rml::Vector2f from = centre(element);
        mouseMove(from);
        mouseButton(true);
        for (int step = 1; step <= 4; ++step)
            mouseMove(from + (to - from) * (float(step) / 4.f));
        mouseButton(false);
    }

    void key(SDL_Keycode code)
    {
        for (bool down : {true, false}) {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.windowID = SDL_GetWindowID(window());
            event.key.key = code;
            event.key.mod = SDL_GetModState();
            event.key.down = down;
            SDL_PushEvent(&event);
            // RmlUi's SDL code reads modifiers from SDL_GetModState when it handles the event, so handle it now
            frames(1);
        }
    }

    void withModifier(SDL_Keymod mod, const std::function<void()>& action)
    {
        SDL_SetModState(mod);
        action();
        SDL_SetModState(SDL_KMOD_NONE);
    }

    void text(const char* utf8)
    {
        // One event per character, as typing sends them; literals only, they outlive the events
        for (const char* c = utf8; *c; ++c) {
            static thread_local std::string buffers[256];
            std::string& one = buffers[static_cast<unsigned char>(*c)];
            one.assign(1, *c);
            SDL_Event event{};
            event.type = SDL_EVENT_TEXT_INPUT;
            event.text.windowID = SDL_GetWindowID(window());
            event.text.text = one.c_str();
            SDL_PushEvent(&event);
            frames(1);
        }
    }

    tmui::App& app_;
    Rml::ElementDocument* document_;
    cm::Workbench& bench_;
    fs::path project_;
    std::string dir_;
    int passed_ = 0, total_ = 0;
    Rml::Vector2f mouse_{};
};

/** C++ that looks like real code, so highlighting has every kind of token to do */
std::string generateSource(std::size_t lines)
{
    static const char* const shapes[] = {
        "// Section %zu: generated for the bench",
        "static int value_%zu = %zu; // a counter",
        "std::string name_%zu = \"item number %zu\";",
        "for (int i = 0; i < %zu; ++i) { total += i * 2; }",
        "if (value_%zu > 0x%zx) { return compute(value_%zu); }",
        "struct Point%zu { float x = 0.f, y = 1.5f; };",
        "    auto result = transform(begin, end, [](auto v) { return v + %zu; });",
        "",
    };
    std::string out;
    out.reserve(lines * 48);
    char line[256];
    for (std::size_t i = 0; i < lines; ++i) {
        std::snprintf(line, sizeof line, shapes[i % 8], i, i, i);
        out += line;
        if (i + 1 < lines)
            out += '\n';
    }
    return out;
}

/** Mean, median, 95th percentile and worst of [ms], printed as a line and kept in [json] under [key] */
void summarize(const char* what, std::vector<double> ms, nlohmann::json& json, const char* key)
{
    if (ms.empty())
        return;
    std::sort(ms.begin(), ms.end());
    double sum = 0;
    for (double m : ms)
        sum += m;
    const double mean = sum / double(ms.size()), median = ms[ms.size() / 2], p95 = ms[ms.size() * 95 / 100];
    std::printf("%-32s mean %.2f ms, median %.2f, 95th %.2f, worst %.2f (%zu)\n", what, mean, median, p95, ms.back(),
                ms.size());
    json[key] = {{"meanMs", mean}, {"medianMs", median}, {"p95Ms", p95}, {"worstMs", ms.back()}, {"count", ms.size()}};
}

using BenchClock = std::chrono::steady_clock;

double millis(BenchClock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// When the process got going: static initialization, before main, as close to its start as the program can see
const BenchClock::time_point gProcessStart = BenchClock::now();

/**
 * The benchmark, in the whole workbench (islands, bars and side panels, as people see it). What CI watches (Phase 9,
 * part 4; tests/bench-report.py compares runs):
 *   startup:  to the window, and to the welcome screen's first frame
 *   open:     a project, to its first frame; a 2,000-line file, to its first frame
 *   typing:   in that file, each keystroke from its SDL event to the frame that shows it, and how long highlighting
 *             takes to catch up; then the same keystroke latency in the big generated file ([lines], 1,000,000)
 *   scroll:   frames scrolling the big file, highlighted
 * Frames don't wait for vsync, so they're the app's own time
 */
int runBench(tmui::App& app, cm::Workbench& workbench, const fs::path& project, std::size_t lines,
             BenchClock::time_point windowShown, const std::string& jsonPath)
{
    nlohmann::json out;
    auto frame = [&] {
        const auto start = BenchClock::now();
        app.frame({.wait = false, .forceRender = true});
        workbench.afterFrame();
        return millis(BenchClock::now() - start);
    };

    // Startup: the welcome screen, drawn
    frame();
    const double firstFrame = millis(BenchClock::now() - gProcessStart);
    out["startup"] = {{"windowMs", millis(windowShown - gProcessStart)}, {"firstFrameMs", firstFrame}};
    std::printf("startup: window %.1f ms, first frame %.1f ms\n", millis(windowShown - gProcessStart), firstFrame);

    const fs::path typingFile = project / "src" / "typing.cpp";
    const fs::path bigFile = project / "src" / "generated.cpp";
    writeFile(typingFile, generateSource(2000));
    writeFile(bigFile, generateSource(lines));
    // Highlighting on for the big file too, as in the spike's numbers
    workbench.settings().set("files.largeFileMB", 4096.0);
    auto openStart = BenchClock::now();
    workbench.openProject(project);
    frame();
    out["openProjectMs"] = millis(BenchClock::now() - openStart);
    workbench.toolWindows().show("project", false);
    workbench.toolWindows().show("notifications", false);

    // Opens [file] and waits for its highlighting; returns its tab and how long to the first frame
    auto open = [&](const fs::path& file, double& firstFrameMs) -> cm::EditorTab* {
        const auto start = BenchClock::now();
        cm::EditorTab* tab = workbench.editors().open(file);
        if (!tab)
            return nullptr;
        frame();
        firstFrameMs = millis(BenchClock::now() - start);
        const auto parseStart = BenchClock::now();
        while (tab->editor->syntax() && (!tab->editor->syntax()->hasTree() || tab->editor->syntax()->parsing()) &&
               BenchClock::now() - parseStart < std::chrono::seconds(180))
            frame();
        for (int i = 0; i < 10; ++i)
            frame();
        return tab;
    };

    SDL_Window* window = app.window().sdlWindow();
    // Text as a keyboard sends it: one event per character, which must outlive the event
    static const std::string chars[] = {"i", "n", "t", " ", "x", "=", "1", ";"};
    auto push = [&](int i) {
        SDL_Event event{};
        if (i % 40 == 39) {
            // Now and then a new line, which indents
            for (bool down : {true, false}) {
                event = {};
                event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                event.key.windowID = SDL_GetWindowID(window);
                event.key.key = SDLK_RETURN;
                event.key.down = down;
                SDL_PushEvent(&event);
            }
            return;
        }
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = SDL_GetWindowID(window);
        event.text.text = chars[i % 8].c_str();
        SDL_PushEvent(&event);
    };
    // Types [count] keystrokes into [tab] at [line]: each one's latency, and how long each took to be highlighted.
    // False if the text didn't arrive, as then the times would be of nothing
    auto type = [&](cm::EditorTab* tab, std::size_t line, int count, std::vector<double>& latency, std::vector<double>* highlight) {
        cm::EditorElement* editor = tab->editor;
        const std::size_t sizeBefore = editor->buffer().length();
        editor->setCaret(editor->buffer().lineStart(line));
        editor->focusEditor();
        frame();
        for (int i = 0; i < count; ++i) {
            push(i);
            const auto start = BenchClock::now();
            for (;;) {
                const tmui::FrameResult result = app.frame({.wait = false});
                workbench.afterFrame();
                if (result.rendered || BenchClock::now() - start > std::chrono::seconds(2))
                    break;
            }
            latency.push_back(millis(BenchClock::now() - start));
            if (highlight && editor->syntax()) {
                while (editor->syntax()->parsing() && BenchClock::now() - start < std::chrono::seconds(5))
                    frame();
                highlight->push_back(millis(BenchClock::now() - start));
            }
        }
        // Every character but the new lines, at least (they add indentation too)
        const std::size_t typed = editor->buffer().length() - sizeBefore;
        if (typed < std::size_t(count - count / 40)) {
            std::fprintf(stderr, "bench: typed %d keys, but %zu bytes arrived\n", count, typed);
            return false;
        }
        return true;
    };

    double typingOpenMs = 0;
    cm::EditorTab* typing = open(typingFile, typingOpenMs);
    if (!typing)
        return 1;
    out["openFileMs"] = typingOpenMs;
    std::printf("open a 2,000-line file to its first frame: %.1f ms\n", typingOpenMs);
    std::vector<double> keystroke, highlighted;
    if (!type(typing, 1000, 200, keystroke, &highlighted))
        return 1;
    summarize("typing: keystroke to frame", keystroke, out, "typing");
    summarize("typing: keystroke to highlighted", highlighted, out, "typingHighlighted");

    double bigOpenMs = 0;
    cm::EditorTab* big = open(bigFile, bigOpenMs);
    if (!big)
        return 1;
    cm::EditorElement* editor = big->editor;
    const bool highlightedBig = editor->syntax() && editor->syntax()->hasTree();
    std::printf("file: %zu lines, highlighted: %s\n", lines, highlightedBig ? "yes" : "no");
    std::printf("open to first frame: %.1f ms\n", bigOpenMs);
    out["bigFile"] = {{"lines", lines}, {"highlighted", highlightedBig}, {"openMs", bigOpenMs}};
    std::vector<double> bigKeystroke;
    if (!type(big, lines / 2, 100, bigKeystroke, nullptr))
        return 1;
    summarize("typing in the big file", bigKeystroke, out, "typingBigFile");

    std::vector<double> scroll, render;
    editor->setCaret(0);
    for (int i = 0; i < 600; ++i) {
        editor->scrollBy(editor->lineHeight() * 3);
        scroll.push_back(frame());
        render.push_back(editor->stats().lastRenderMs);
    }
    summarize("scroll frame", scroll, out, "scroll");
    summarize("  of which editor OnRender", render, out, "scrollRender");
    std::printf("renderer: %s\n", app.window().rendererName());
    out["renderer"] = app.window().rendererName();
    out["version"] = cm::kVersion;

    if (!jsonPath.empty()) {
        std::ofstream file(jsonPath, std::ios::binary);
        file << out.dump(2) << "\n";
        if (!file) {
            std::fprintf(stderr, "couldn't write %s\n", jsonPath.c_str());
            return 1;
        }
    }
    return 0;
}

/** A small project for the self-test, in a fresh temporary folder */
fs::path makeSampleProject(const fs::path& base)
{
    const fs::path root = base / "sample-project";
    writeFile(root / "src/main.cpp", "#include \"util/strings.hpp\"\n\nint main() {\n    return 0;\n}\n");
    writeFile(root / "src/util/strings.hpp", "#pragma once\n\n#include <string>\n\nstd::string trim(std::string text);\n");
    writeFile(root / "README.md", "# Sample\n\nA project for CodeMan's self-test.\n");
    writeFile(root / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.24)\nproject(sample CXX)\nadd_executable(sample src/main.cpp)\n");
    writeFile(root / "build/main.o", "not shown");
    return root;
}

} // namespace

int main(int argc, char** argv)
{
    const Options options = parseArgs(argc, argv);
    if (options.version) {
        std::printf("CodeMan %s%s%s\n", cm::kVersion, *cm::kBuildId ? " " : "", cm::kBuildId);
        return 0;
    }
    tmui::Resources::mount("codeman", TMUI_RESOURCES(codeman));
    // The id the desktop entry is named for (packaging/linux), which Wayland and X11 match the window to
    SDL_SetAppMetadata("CodeMan", cm::kVersion, "com.mr0btain.CodeMan");

    // Self-tests use a throwaway data folder and project, so they never touch the user's
    fs::path scratch;
    if (options.selftest || options.bench) {
        std::random_device random;
        scratch = fs::temp_directory_path() / ("codeman-selftest-" + std::to_string(random()));
        fs::create_directories(scratch);
    }
    // The SDK's Zig sample, installed before the app starts, as a language pack is
    if (options.selftest) {
        std::error_code ec;
        fs::create_directories(scratch / "data/extensions", ec);
        fs::copy(fs::path(CM_SDK_SAMPLES) / "zig", scratch / "data/extensions/zig", fs::copy_options::recursive, ec);
    }

    const fs::path dataDir = !scratch.empty() ? scratch / "data" : !options.dataDir.empty() ? fs::path(options.dataDir) : userDataDir();
    // From here on, a crash leaves a report, shown at the next start (Workbench::showCrashReports)
    cm::installCrashHandler(dataDir / "crashes", std::string("CodeMan ") + cm::kVersion + (*cm::kBuildId ? std::string(" (") + cm::kBuildId + ")" : "") +
                                                 "\nSystem: " + cm::systemDescription() + "\n");

    tmui::AppOptions appOptions{.window = {.title = "CodeMan", .width = 1280, .height = 820},
                                .organization = "CodeMan",
                                .appName = "CodeMan",
                                .rememberTheme = false};
    appOptions.theme.dark = !options.light;
    // workbench.scale: the display's scale times the user's. The kit sets the ratio from the window's scale option,
    // so this applies from the start; the self-test and benchmarks keep the display's own
    if (scratch.empty()) {
        cm::Settings settings;
        settings.loadUser(dataDir / "settings.json");
        const double factor = std::clamp(settings.getFromUser("workbench.scale", 1.0), 0.8, 1.6);
        if (std::abs(factor - 1.0) > 0.01 && SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            const float display = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
            appOptions.window.scale = (display > 0.f ? display : 1.f) * float(factor);
        }
    }
    if (options.bench)
        appOptions.window.vsync = false;
    auto app = tmui::App::create(appOptions);
    if (!app)
        return 1;
    setWindowIcon(app->window().sdlWindow());
    const auto windowShown = BenchClock::now();
    Rml::Debugger::Initialise(app->context());
    cm::EditorElement::registerElement();
    cm::TerminalElement::registerElement();
    // RmlUi's SDL backend has no key for "=" (only SDLK_PLUS, which no US keyboard sends), so Ctrl+= wouldn't reach
    // the keymap. SDL runs this filter on each event before queueing it, and queues the event as the filter leaves it
    SDL_SetEventFilter(
        [](void*, SDL_Event* event) {
            if ((event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP) && event->key.key == SDLK_EQUALS)
                event->key.key = SDLK_PLUS;
            return true;
        },
        nullptr);

    Rml::ElementDocument* document = app->loadDocument("codeman://workbench.rml");
    if (!document)
        return 1;

    int result = 0;
    {
        cm::Workbench workbench(*app, document, dataDir);
        if (options.light)
            workbench.settings().set("theme.dark", false);
        // Tests never ask the real release feed: the self-test stands one in where it checks
        if (options.selftest || options.bench)
            workbench.settings().set("updates.check", false);

        if (options.bench) {
            result = runBench(*app, workbench, makeSampleProject(scratch), options.benchLines, windowShown, options.benchJson);
            workbench.shutdown();
        } else if (options.selftest) {
            if (!options.selftestDir.empty())
                fs::create_directories(options.selftestDir);
            SelfTest test(*app, document, workbench, makeSampleProject(scratch), options.selftestDir);
            result = test.run();
            workbench.shutdown();
        } else {
            if (!options.folder.empty())
                workbench.openProject(options.folder);
            else if (workbench.settings().get("startup.reopenLastProject", true)) {
                cm::RecentProjects recent(dataDir / "recent-projects.json");
                if (!recent.all().empty() && fs::is_directory(recent.all().front().path))
                    workbench.openProject(recent.all().front().path);
            }

            // A report from last time, if CodeMan crashed
            workbench.showCrashReports();

            if (!options.screenshot.empty()) {
                for (int i = 0; i < 4; ++i) {
                    app->frame({.wait = false, .forceRender = true});
                    workbench.afterFrame();
                }
                app->frame({.wait = false, .forceRender = true, .screenshot = options.screenshot});
            } else {
                SDL_Window* window = app->window().sdlWindow();
                for (;;) {
                    const tmui::FrameResult frame = app->frame();
                    if (!frame.running)
                        break;
                    workbench.tick();
                    if (frame.rendered)
                        workbench.afterFrame();
                    // F8: RmlUi's debugger
                    if (SDL_GetKeyboardFocus() == window && SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F8]) {
                        Rml::Debugger::SetVisible(!Rml::Debugger::IsVisible());
                        while (SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F8])
                            SDL_PumpEvents();
                    }
                }
            }
            workbench.shutdown();
        }
    }
    if (!scratch.empty()) {
        std::error_code ec;
        fs::remove_all(scratch, ec);
    }
    return result;
}
