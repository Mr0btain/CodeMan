#include "Workbench.hpp"

#include <codeman/Version.hpp>

#include "ui/ColorText.hpp"
#include "ui/FontFiles.hpp"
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

#include "FileIcons.hpp"
#include "ext/Packs.hpp"
#include "project/JUnit.hpp"
#include "project/JavaProject.hpp"
#include "syntax/Syntax.hpp"
#include "lsp/Positions.hpp"
#include "core/Process.hpp"
#include <cstdlib>
#include "core/Processes.hpp"
#include "core/TextFile.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <cctype>
#include <ctime>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** A file's name as it's compared with the ones extensions may not write: trailing dots and spaces dropped and ASCII
    lower-cased, as Windows does, and every other character a '?' that matches any letter, as case folding can turn
    one into an ASCII letter (the dotless i, the Kelvin sign) */
std::string foldName(const std::string& name)
{
    std::string out;
    for (std::size_t i = 0; i < name.size();) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x80) {
            out += char(std::tolower(c));
            ++i;
        } else {
            out += '\x01';
            ++i;
            while (i < name.size() && (static_cast<unsigned char>(name[i]) & 0xC0) == 0x80)
                ++i;
        }
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();
    return out;
}

/** Whether [name] has a character a file system may ignore in a name (HFS+ drops zero-width ones, so ".g\u200Bit" is
    .git there), or isn't UTF-8: such a name could be any other */
bool hasIgnorable(const std::string& name)
{
    for (std::size_t i = 0; i < name.size();) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (extra < 0 || i + std::size_t(extra) >= name.size() + (extra == 0 ? 1 : 0))
            return true;
        char32_t cp = extra == 0 ? c : c & (0x3F >> extra);
        for (int k = 1; k <= extra; ++k) {
            const unsigned char more = static_cast<unsigned char>(name[i + std::size_t(k)]);
            if ((more & 0xC0) != 0x80)
                return true;
            cp = (cp << 6) | (more & 0x3F);
        }
        i += std::size_t(extra) + 1;
        // Unicode's default-ignorable code points
        const bool ignorable = cp == 0xAD || cp == 0x34F || cp == 0x61C || (cp >= 0x115F && cp <= 0x1160) ||
                               (cp >= 0x17B4 && cp <= 0x17B5) || (cp >= 0x180B && cp <= 0x180F) ||
                               (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
                               (cp >= 0x2060 && cp <= 0x206F) || cp == 0x3164 || (cp >= 0xFE00 && cp <= 0xFE0F) ||
                               cp == 0xFEFF || cp == 0xFFA0 || (cp >= 0xFFF0 && cp <= 0xFFF8) ||
                               (cp >= 0x1BCA0 && cp <= 0x1BCA3) || (cp >= 0x1D173 && cp <= 0x1D17A) ||
                               (cp >= 0xE0000 && cp <= 0xE0FFF);
        if (ignorable)
            return true;
    }
    return false;
}

/** Whether a folded name is [pattern] (lower case, a leading '*' for any start) */
bool nameIs(const std::string& folded, std::string_view pattern)
{
    const bool suffix = !pattern.empty() && pattern.front() == '*';
    if (suffix)
        pattern.remove_prefix(1);
    if (folded.size() < pattern.size() || (!suffix && folded.size() != pattern.size()))
        return false;
    const std::size_t from = folded.size() - pattern.size();
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char c = folded[from + i];
        if (c != pattern[i] && !(c == '\x01' && std::isalpha(static_cast<unsigned char>(pattern[i]))))
            return false;
    }
    return true;
}

/** Why an extension may not write [relative] (to the project), or empty. Folders and files that git, CMake, make,
    Gradle, Maven or the Java and Kotlin servers act on by themselves once the project is trusted: a change there runs
    code without the user doing anything */
std::string protectedForExtensions(const fs::path& relative)
{
    static constexpr std::string_view folders[] = {".git", ".codeman", "buildsrc", ".mvn", ".settings", "cmakefiles"};
    static constexpr std::string_view files[] = {
        "cmakelists.txt", "*.cmake", "cmakepresets.json", "cmakeuserpresets.json", "makefile", "gnumakefile", "*.mk",
        "*.gradle", "*.gradle.kts", "gradle.properties", "gradle-wrapper.properties", "*.versions.toml", "gradlew",
        "gradlew.bat", "mvnw", "mvnw.cmd", "pom.xml", ".factorypath", ".classpath", ".project", "*.jar", "*.class",
        "cmakecache.txt", "*.ninja", "*.make"};
    for (const fs::path& part : relative) {
        const std::string name = part.string();
        // A Windows short name (GIT~1) could be any of them
        for (std::size_t at = name.find('~'); at != std::string::npos; at = name.find('~', at + 1))
            if (at + 1 < name.size() && std::isdigit(static_cast<unsigned char>(name[at + 1])))
                return "extensions can't write to a short name like " + name;
#ifdef _WIN32
        if (name.find(':') != std::string::npos)
            return "extensions can't write to a stream: " + name;
#endif
        if (hasIgnorable(name))
            return "extensions can't write to a name with an invisible character: " + name;
        const std::string folded = foldName(name);
        for (std::string_view folder : folders)
            if (nameIs(folded, folder))
                return "extensions can't write in " + name;
    }
    const std::string folded = foldName(relative.filename().string());
    for (std::string_view file : files)
        if (nameIs(folded, file))
            return "extensions can't write " + relative.filename().string() + ": changing it runs the build";
    return {};
}

/** Commands in each menu, in order; "-" starts a new group (shown as a gap for now) */
/** What separates the entries of a classpath: ':', or ';' on Windows */
char pathListSeparator()
{
#ifdef _WIN32
    return ';';
#else
    return ':';
#endif
}

const std::vector<std::pair<std::string, std::vector<std::string>>> menus = {
    {"file", {"file.newProject", "file.openFolder", "file.openRecent", "file.newFile", "file.newFolder", "file.save", "file.saveAll",
              "file.reload", "file.toggleReadOnly", "editor.close", "file.closeProject", "project.trust", "java.chooseJdk", "app.settings",
              "app.openSettingsFile", "app.quit"}},
    {"edit", {"edit.undo", "edit.redo", "edit.cut", "edit.copy", "edit.paste", "edit.selectAll", "find.find",
              "find.replace", "find.next", "find.previous", "find.inFiles", "find.replaceInFiles", "edit.duplicate",
              "edit.deleteLine", "edit.joinLines", "edit.toggleCase"}},
    {"selection", {"edit.extendSelection", "edit.shrinkSelection", "edit.selectNextOccurrence",
                   "edit.unselectOccurrence", "edit.selectAllOccurrences", "edit.addCaretAbove", "edit.addCaretBelow",
                   "edit.moveLineUp", "edit.moveLineDown"}},
    {"view", {"view.toggleProject", "view.toggleStructure", "view.toggleFind", "view.toggleProblems", "view.toggleHierarchy", "view.toggleCMake", "view.toggleCommit", "view.toggleGit", "view.toggleTerminal", "terminal.newTab", "view.toggleNotifications", "view.hideToolWindows",
              "view.restoreToolButtons", "view.softWrap", "view.splitRight", "view.unsplit", "view.compact",
              "view.mainMenuBar", "view.toggleDark"}},
    {"navigate", {"navigate.searchEverywhere", "navigate.gotoFile", "navigate.gotoLine", "navigate.findAction",
                  "navigate.recentFiles", "navigate.recentLocations", "navigate.gotoClass", "navigate.gotoSymbol", "navigate.declaration", "navigate.findUsages", "navigate.callHierarchy", "navigate.typeHierarchy", "navigate.switchHeaderSource", "navigate.back", "navigate.forward", "edit.matchingBracket", "editor.nextTab", "editor.previousTab",
                  "project.reveal"}},
    {"code", {"code.completion", "code.parameterInfo", "code.showActions", "code.reformat", "code.autoIndent", "refactor.rename", "edit.commentLine", "edit.commentBlock", "edit.newLineAbove", "editor.collapse", "editor.expand",
              "editor.collapseAll", "editor.expandAll", "lsp.restart", "lsp.downloadServer", "file.lineEndingLF", "file.lineEndingCRLF"}},
    {"build", {"build.build", "build.buildProject", "build.rebuild", "build.clean", "build.stop", "build.chooseTarget",
               "cmake.reload", "cmake.stop", "make.reload", "make.stop", "cmake.toolchains", "view.toggleBuild"}},
    {"run", {"run.run", "debug.debug", "run.stop", "run.editConfigurations", "build.chooseTarget", "debug.resume",
             "debug.attach", "debug.downloadDebugger", "debug.pause", "debug.stepOver", "debug.stepInto", "debug.stepOut", "debug.runToCursor",
             "debug.setNextStatement", "debug.evaluate", "debug.addWatch",
             "debug.toggleBreakpoint",
             "debug.editBreakpoint", "debug.toggleBreakpointEnabled", "debug.addFunctionBreakpoint",
             "debug.viewBreakpoints", "debug.removeAllBreakpoints", "test.runAll", "test.rerunFailed", "test.refresh", "view.toggleRun",
             "view.toggleDebug", "view.toggleTests"}},
    {"git", {"vcs.commit", "vcs.push", "vcs.pull", "vcs.fetch", "vcs.cancelNetwork", "vcs.branches", "vcs.newBranch",
             "vcs.annotate", "vcs.showDiff", "vcs.refresh", "view.toggleCommit", "view.toggleGit"}},
    {"tools", {"extensions.install", "extensions.restart", "extensions.permissions", "view.tool.extensions"}},
    {"help", {"help.quickDocumentation", "app.showDefaultSettings", "help.checkForUpdates", "help.about"}},
};

/** [text] without the spaces around it */
std::string trim(const std::string& text)
{
    const std::size_t from = text.find_first_not_of(" \t\r\n");
    if (from == std::string::npos)
        return {};
    return text.substr(from, text.find_last_not_of(" \t\r\n") - from + 1);
}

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
    // Language servers CodeMan downloads go in the data folder; the full installer's come with the app
    // (CODEMAN_TOOLS points elsewhere, for tests and packagers)
    setServerInstallRoot(dataDir_ / "servers");
    if (const char* tools = std::getenv("CODEMAN_TOOLS"); tools && *tools)
        setBundledToolsRoot(tools);
    else
        setBundledToolsRoot(defaultBundledToolsRoot(executableFolder()));
    timers_ = std::make_unique<Timers>(app_);
    tooltips_ = std::make_unique<Tooltips>(*timers_, document_);
    tools_ = std::make_unique<ToolWindows>(app_, *tooltips_, document_);
    tools_->onChange = [this] { extensionWindowsChanged(); };
    editors_ = std::make_unique<EditorArea>(app_, document_->GetElementById("editors"));
    addToolWindows();
    findInFiles_ = std::make_unique<FindInFilesView>(app_, *timers_, tools_->content("find"));
    findInFiles_->baseOptions = [this] { return findOptions(); };
    findInFiles_->onOpenMatch = [this](const fs::path& path, std::size_t offset, std::size_t length) { openAt(path, offset, length); };
    findInFiles_->onReplaceAll = [this](const std::vector<FileMatches>& files, const Matcher& matcher, const std::string& with) {
        return replaceInFiles(files, matcher, with);
    };
    findInFiles_->onShowToolWindow = [this](bool show) { setFindWindowVisible(show); };
    findInFiles_->onMessage = [this](const std::string& text) { message(text); };
    editors_->onShortcut = [this](Rml::Event& event) { return runEditorShortcut(event); };
    editors_->onConflict = [this](EditorTab& tab) { showConflict(tab); };
    project_ = std::make_unique<ProjectView>(app_, tools_->content("project"));
    vcs_ = std::make_unique<Vcs>(app_, settings_);
    project_->nameClass = [this](const fs::path& path) { return vcsClass(path); };
    editors_->nameClass = [this](const fs::path& path) { return vcsClass(path); };
    vcs_->onStatus = [this] {
        ++vcsVersion_;
        project_->restyle();
        editors_->restyleTabs();
        renderCommitView();
        const GitStatus& status = vcs_->status();
        if (status.head + "\n" + status.branch != logHead_ || !vcs_->active())
            logStale_ = true;
    };
    vcs_->onBase = [this](const fs::path&) { ++vcsVersion_; };
    structure_ = std::make_unique<StructureView>(document_->GetElementById("structure"));
    structure_->onJump = [this](std::size_t offset) {
        if (EditorTab* tab = editors_->active()) {
            tab->editor->setCaret(offset);
            tab->editor->revealCaret(true);
            editors_->focusActive();
        }
    };
    editors_->onSyntaxUpdated = [this](EditorTab& tab) {
        if (&tab == editors_->active() && tools_->visible("structure"))
            structure_->show(&tab, true);
    };

    editors_->onMessage = [this](const std::string& text) { message(text); };
    editors_->onOpened = [this](const fs::path& path) {
        noteRecentFile(path);
        extensionEvent(ExtensionEvent::Kind::Opened, path);
    };
    editors_->onSaved = [this](const fs::path& path) {
        extensionEvent(ExtensionEvent::Kind::Saved, path);
        vcsChanged();
        if (EditorTab* tab = editors_->find(path))
            servers_->saved(*tab);
        // As a file watcher would see it: a build file saved reaches JDT LS too, which doesn't open it
        servers_->filesChanged({{path, LspClient::FileChange::Changed}});
        // A main method added or taken away
        if (path.extension() == ".java")
            refreshJavaMains();
        else if (path.extension() == ".kt")
            buildSymbols(); // then refreshKotlinMains
        // Saving a settings file applies it
        if (path == settings_.userFile() || (hasProject() && path == root_ / ".codeman" / "settings.json"))
            settings_.reload();
    };

    // Language servers follow the tabs
    servers_ = std::make_unique<LanguageServers>(app_, settings_);
    // Servers that run on Java: the project's JDK if it's new enough, else the newest that is
    servers_->javaFor = [this](int minimum) -> std::string {
        if (const Jdk* jdk = projectJdk(); jdk && jdk->feature >= minimum)
            return jdk->java().string();
        const Jdk* jdk = pickJdk(jdks_, {}, minimum);
        return jdk ? jdk->java().string() : std::string();
    };
    servers_->onNeedJava = [this](int minimum) {
        // Not from inside the server's start: the download may finish (or fail) and restart it
        app_.post([this, minimum, alive = std::weak_ptr<char>(alive_)] {
            if (!alive.expired())
                needJdk(minimum);
        });
    };
    servers_->jdkHome = [this] {
        const Jdk* jdk = projectJdk();
        return jdk ? jdk->home.string() : std::string();
    };
    // JDT LS compiles each project against the JDK its build asks for, by these names
    // JDT LS's Gradle import: the Kotlin compiler's classes on its classpath, for Java code that uses them
    servers_->values["gradleArguments"] = [this] {
        const fs::path script = kotlinClassesScript();
        return script.empty() ? nlohmann::json() : nlohmann::json("--init-script " + script.string());
    };
    // A build without a wrapper imports with the Gradle the user chose (gradle.path: its bin/gradle); else JDT LS's own
    servers_->values["gradleHome"] = [this] {
        fs::path program = settings_.getFromUser("gradle.path", std::string());
        // Else the Gradle CodeMan downloaded, when there's none on PATH (JDT LS would download one of its own)
        if (program.empty() && findOnPath("gradle").empty())
            if (const BuildToolDef* tool = packRegistry().buildTool("gradle"))
                program = installedProgram(tool->id, tool->download);
        if (program.empty() || program.parent_path().filename() != "bin")
            return nlohmann::json();
        return nlohmann::json(program.parent_path().parent_path().string());
    };
    servers_->values["javaSourcePaths"] = [this] { return nlohmann::json(javaSourceFolders(root_, index_.files())); };
    servers_->values["javaRuntimes"] = [this] {
        nlohmann::json runtimes = nlohmann::json::array();
        const Jdk* chosen = projectJdk();
        std::set<std::string> named;
        for (const Jdk& jdk : jdks_) {
            if (jdk.feature < 1)
                continue;
            const std::string name = jdk.feature <= 8 ? "JavaSE-1." + std::to_string(jdk.feature) : "JavaSE-" + std::to_string(jdk.feature);
            if (!named.insert(name).second)
                continue; // the newest of each release
            nlohmann::json runtime = {{"name", name}, {"path", jdk.home.string()}};
            if (chosen && jdk.home == chosen->home)
                runtime["default"] = true;
            runtimes.push_back(runtime);
        }
        return runtimes;
    };
    servers_->onMessage = [this](const std::string& text) { message(text); };
    servers_->onDiagnostics = [this](const fs::path& file) { diagnosticsChanged(file); };
    servers_->onStatus = [this] {
        serverStatusChanged_ = true;
        // JDT LS ready, or done importing: its main classes, for run configurations
        bool ready = false, busy = false;
        for (const LanguageServers::Status& s : servers_->statuses())
            if (s.id == "jdtls") {
                ready = s.state == LanguageServers::State::Ready;
                busy = !s.progress.empty();
            }
        if (ready && (!jdtlsReady_ || (jdtlsBusy_ && !busy)))
            refreshJavaMains();
        jdtlsReady_ = ready;
        jdtlsBusy_ = busy;
        kotlinStatusChanged();
    };
    editors_->onTabOpened = [this](EditorTab& tab) {
        servers_->opened(tab);
        diagnosticsChanged(tab.path);
        // A click on a line number toggles a breakpoint there
        tab.editor->onGutterClick([this, t = &tab](std::size_t line) {
            toggleBreakpoint(t->path, line);
            return true;
        });
        // A right click, its details: a condition, a hit count, a log message
        tab.editor->onGutterContextClick([this, t = &tab](std::size_t line) {
            const fs::path file = t->path;
            // After this event: the dialog takes the focus
            app_.post([this, file, line, alive = std::weak_ptr<char>(alive_)] {
                if (!alive.expired())
                    editBreakpoint(file, line);
            });
            return true;
        });
        showBreakpoints(tab.path);
    };
    editors_->onTabClosing = [this](EditorTab& tab) {
        servers_->closing(tab);
        extensionEvent(ExtensionEvent::Kind::Closed, tab.path);
    };
    editors_->onTabRenamed = [this](EditorTab& tab, const fs::path& from) { servers_->renamed(tab, from); };
    editors_->onTextChange = [this](EditorTab& tab, const TextChange& change) {
        servers_->changed(tab, change);
        extensionEvent(ExtensionEvent::Kind::Changed, tab.path);
        {
            // Recent locations move with their lines, and an edit is a changed place
            const std::size_t line = tab.editor->buffer().lineOf(change.offset);
            const long removed = long(std::count(change.removed.begin(), change.removed.end(), '\n'));
            const long inserted = long(std::count(change.inserted.begin(), change.inserted.end(), '\n'));
            if (removed != inserted)
                for (RecentLocation& l : recentLocations_)
                    if (l.path == tab.path && l.line > line)
                        l.line = std::size_t(std::max(long(line), long(l.line) - removed + inserted));
            if (lastPlace_ == tab.path && lastPlaceLine_ > line)
                lastPlaceLine_ = std::size_t(std::max(long(line), long(lastPlaceLine_) - removed + inserted));
            recordLocation(tab.path, line, true);
        }
        // Breakpoints move with their lines
        if (!breakpoints_.in(tab.path).empty()) {
            const TextBuffer& buffer = tab.editor->buffer();
            const std::size_t line = buffer.lineOf(change.offset);
            const int removed = int(std::count(change.removed.begin(), change.removed.end(), '\n'));
            const int inserted = int(std::count(change.inserted.begin(), change.inserted.end(), '\n'));
            if (breakpoints_.textChanged(tab.path, int(line), int(change.offset - buffer.lineStart(line)), removed, inserted)) {
                showBreakpoints(tab.path);
                debugs_->breakpointsChanged(tab.path);
            }
        }
        if (completion_)
            completion_->textChanged(tab, change);
    };
    editors_->onTextReset = [this](EditorTab& tab) {
        servers_->reset(tab);
        extensionEvent(ExtensionEvent::Kind::Changed, tab.path);
    };
    editors_->onModifierClick = [this](EditorTab& tab, std::size_t offset) { return insight_->gotoDefinition(tab, offset); };
    problems_ = std::make_unique<ProblemsView>(document_->GetElementById("problems"));
    problems_->onOpen = [this](const fs::path& file, const Diagnostic& problem) {
        const bool utf8 = servers_->utf8(file);
        app_.post([this, file, problem, utf8, alive = std::weak_ptr<char>(alive_)] {
            if (!alive.expired())
                goTo(file, problem.start, utf8);
        });
    };
    insight_ = std::make_unique<CodeInsight>(app_, *timers_, document_, *editors_, *servers_);
    editors_->onStateChange = [this] {
        if (insight_)
            insight_->caretMoved();
    };
    insight_->onMessage = [this](const std::string& text) { status(text); };
    completion_ = std::make_unique<CodeCompletion>(app_, document_, *editors_, *servers_);
    completion_->onMessage = [this](const std::string& text) { status(text); };
    refactoring_ = std::make_unique<Refactoring>(app_, document_, *editors_, *servers_, settings_);
    refactoring_->onMessage = [this](const std::string& text) { status(text); };
    refactoring_->onOpen = [this](const fs::path& path) { goTo(path, {}, true); };
    refactoring_->projectRoot = [this] { return root_; };
    annotations_ = std::make_unique<Annotations>(app_, *editors_, *servers_, settings_);
    hierarchy_ = std::make_unique<HierarchyView>(app_, document_->GetElementById("hierarchy"), *editors_, *servers_);
    hierarchy_->onMessage = [this](const std::string& text) { status(text); };
    hierarchy_->onOpen = [this](const fs::path& file, LspPosition position, bool utf8) { goTo(file, position, utf8); };
    cmake_ = std::make_unique<CMakeProjects>(app_, settings_);
    cmakeView_ = std::make_unique<CMakeView>(document_->GetElementById("cmake"));
    cmakeView_->onTrust = [this] { cmake_->trust(); };
    cmake_->onOutput = [this](const std::string& text, bool start) { cmakeView_->output(text, start); };
    cmake_->onMessage = [this](const std::string& text) { message(text); };
    cmake_->onCompileCommands = [this](const fs::path& dir) { servers_->setCompileCommandsDir(dir); };
    cmake_->onTrusted = [this] {
        projectTrusted_ = true;
        servers_->setTrusted(true);
        saveSessionNow();
    };
    builds_ = std::make_unique<Builds>(app_, *cmake_);
    buildView_ = std::make_unique<OutputView>(document_->GetElementById("build"));
    extensionLog_ = std::make_unique<OutputView>(document_->GetElementById("extensions-log"));
    runs_ = std::make_unique<Runs>(app_, *cmake_, *builds_);
    runs_->throughKotlin = [this](const RunConfiguration& config) { return throughKotlin(config); };
    runs_->prepareKotlin = [this](const RunConfiguration& config, bool debug, Runs::JvmSession done) {
        prepareKotlinLaunch(config, debug, std::move(done));
    };
    runs_->prepareJava = [this](const RunConfiguration& config, Runs::JavaPrepared done) {
        prepareJavaLaunch(config, [done, mainClass = config.mainClass](JavaLaunch launch, std::string why) {
            if (!why.empty())
                return done({}, why);
            std::vector<std::string> command = {launch.java};
            if (!launch.modulePaths.empty()) {
                std::string paths;
                for (const std::string& p : launch.modulePaths)
                    paths += (paths.empty() ? "" : std::string(1, pathListSeparator())) + p;
                command.insert(command.end(), {"--module-path", paths, "--add-modules", "ALL-MODULE-PATH"});
            }
            if (!launch.classPaths.empty()) {
                std::string paths;
                for (const std::string& p : launch.classPaths)
                    paths += (paths.empty() ? "" : std::string(1, pathListSeparator())) + p;
                command.insert(command.end(), {"-cp", paths});
            }
            command.push_back(mainClass);
            done(std::move(command), {});
        });
    };
    runView_ = std::make_unique<OutputView>(document_->GetElementById("run"), true);
    tests_ = std::make_unique<Tests>(app_, *cmake_, *builds_);
    testsView_ = std::make_unique<TestsView>(document_->GetElementById("tests"));
    tests_->onChange = [this] {
        showTests();
        showBuildTarget();
    };
    tests_->onMessage = [this](const std::string& text) { message(text); };
    tests_->onFinished = [this](int passed, int failed) {
        tools_->setBadge("tests", !tools_->visible("tests"));
        status("Tests: " + std::to_string(passed) + " passed, " + std::to_string(failed) + " failed");
        if (failed > 0 && !tools_->visible("tests"))
            tools_->show("tests", false);
    };
    testsView_->onSelect = [this] { showTests(); };
    debugs_ = std::make_unique<Debugs>(app_, *builds_, *runs_, settings_, breakpoints_);
    debugView_ = std::make_unique<DebugView>(document_->GetElementById("debug"));
    commitView_ = std::make_unique<CommitView>(document_->GetElementById("commit"));
    commitView_->onStage = [this](const std::vector<fs::path>& paths) {
        vcs_->stage(paths, [this](const GitResult& r) {
            if (r.exitCode != 0)
                message("Couldn't stage: " + r.out.substr(0, r.out.find('\n')));
        });
    };
    commitView_->onUnstage = [this](const std::vector<fs::path>& paths) {
        vcs_->unstage(paths, [this](const GitResult& r) {
            if (r.exitCode != 0)
                message("Couldn't unstage: " + r.out.substr(0, r.out.find('\n')));
        });
    };
    commitView_->onCommit = [this](const std::string& text, bool amend) { commitChanges(text, amend); };
    commitView_->onDiff = [this](const fs::path& path, CommitView::Group group) { showChangeDiff(path, group); };
    commitView_->onAmend = [this](bool amend) {
        // Amending starts from the last commit's message
        if (amend && commitView_->message().find_first_not_of(" \t\r\n") == std::string::npos)
            vcs_->lastMessage([this](const std::string& last) {
                if (commitView_->amend() && commitView_->message().find_first_not_of(" \t\r\n") == std::string::npos)
                    commitView_->setMessage(last);
            });
    };
    diffView_ = std::make_unique<DiffView>(document_->GetElementById("diff-view"), document_->GetElementById("editors"));
    diffView_->setColors(app_.theme().colors());
    diffView_->onClose = [this] { editors_->focusActive(); };
    javaBuildView_ = std::make_unique<JavaBuildView>(document_->GetElementById("javabuild"));
    javaBuildView_->onRun = [this](const std::string& goal) {
        // The last task run is what the top bar's Run runs next. A Gradle module's task by its path ("app:run")
        const bool gradle = javaBuild_.kind == JavaBuildKind::Gradle;
        JavaRunChoice choice{.task = true, .name = gradle && !javaModule_.empty() ? javaModule_ + ":" + goal : goal,
                             .module = gradle ? std::string() : javaModule_};
        if (runJavaGoals({choice.name}, choice.module))
            chooseJavaRun(std::move(choice));
    };
    javaBuildView_->onAction = [this] {
        if (!projectTrusted_)
            trustProject();
        else if (buildToolCancel_)
            *buildToolCancel_ = true;
        else if (javaBuildProgram().empty() && !buildToolOffer().empty())
            downloadBuildTool();
        else
            reloadJavaBuild();
    };
    taskRunner_ = std::make_unique<ProcessRunner>(app_);
    taskRunner_->onOutput = [this](const std::string& chunk) {
        if (taskOutput_.size() < (8u << 20))
            taskOutput_ += chunk;
    };
    taskRunner_->onExit = [this](int code) {
        tasksLoading_ = false;
        gradleTasks_ = code == 0 ? parseGradleTasks(stripAnsi(taskOutput_)) : std::vector<GradleTask>();
        tasksError_.clear();
        if (code != 0) {
            // Gradle's own words: the lines after "What went wrong:"
            const std::size_t at = taskOutput_.find("What went wrong:");
            std::string why = at == std::string::npos ? taskOutput_ : taskOutput_.substr(at + 16);
            why.erase(0, why.find_first_not_of(" \r\n"));
            why = why.substr(0, why.find("\n\n"));
            tasksError_ = "Gradle couldn't list the tasks (exit code " + std::to_string(code) + ")" + (why.empty() ? "" : ": " + why);
        }
        renderJavaBuild();
    };
    gitLog_ = std::make_unique<GitLogView>(document_->GetElementById("git-log"));
    gitLog_->onSelect = [this](const GitCommit& commit) { showCommitDetails(commit); };
    gitLog_->onFileDiff = [this](const GitCommit& commit, const GitCommitFile& file) { showCommitFileDiff(commit, file); };
    gitLog_->onMore = [this] {
        if (!vcs_->active() || logLoading_)
            return;
        logLoading_ = true;
        const std::string git = vcs_->git();
        const fs::path root = vcs_->repository();
        const int skip = int(gitLog_->count());
        vcs_->background([this, git, root, skip]() -> std::function<void()> {
            std::vector<GitCommit> commits = parseLog(runGit(git, root, logArgs(300, skip)).out);
            return [this, commits = std::move(commits)]() mutable {
                logLoading_ = false;
                const bool more = commits.size() == 300;
                gitLog_->appendCommits(std::move(commits), more);
            };
        });
    };
    terminalView_ = std::make_unique<TerminalView>(app_, document_->GetElementById("terminal"));
    terminalView_->folder = [this] { return root_; };
    terminalView_->shell = [this] {
        // Only the user's own settings: a cloned project's mustn't pick what runs
        const nlohmann::json value = settings_.userValue("terminal.shell");
        std::vector<std::string> argv;
        if (value.is_string() && !value.get<std::string>().empty())
            argv.push_back(value.get<std::string>());
        else if (value.is_array())
            for (const nlohmann::json& arg : value)
                if (arg.is_string())
                    argv.push_back(arg.get<std::string>());
        return argv;
    };
    terminalView_->onShortcut = [this](Rml::Event& event) { return terminalShortcut(event); };
    terminalView_->onOpenFile = [this](const fs::path& file, int line, int column) {
        BuildProblem place;
        place.file = file;
        place.line = line;
        place.column = column;
        openProblem(place);
    };
    terminalView_->onOpenUrl = [this](const std::string& url) { app_.platform().openUrl(url); };
    terminalView_->onEmpty = [this] {
        if (tools_->visible("terminal"))
            tools_->hide("terminal");
    };
    terminalView_->setColors(app_.theme().terminalColors());
    debugs_->onStart = [this] { debugView_->console().clear(); };
    debugs_->onLine = [this](const std::string& text, const std::string& tone) { debugView_->console().addLine(text, -1, tone, false); };
    debugs_->onMessage = [this](const std::string& text) { message(text); };
    debugs_->onMissing = [this](const std::string& text) {
        // With a download on offer, the message carries it
        const std::string offer = debugs_->downloadable();
        if (offer.empty() || debugs_->downloading()) {
            message(text);
            return;
        }
        // tools.download (the user's own setting): "automatic" gets it, and debugging starts once it's there
        const std::string mode = settings_.getFromUser("tools.download", std::string("automatic"));
        if (mode == "automatic" && !debugDownloadFailed_) {
            message("No debugger was found, so CodeMan is downloading " + offer + ".");
            commands_.run("debug.downloadDebugger");
            return;
        }
        message(text, "Download", [this] { commands_.run("debug.downloadDebugger"); });
    };
    debugs_->onDownloaded = [this](bool ok, const std::string& error) {
        std::function<void()> retry;
        retry.swap(debugRetry_);
        if (ok) {
            const std::optional<DebugAdapter> found = debugs_->findAdapter(debugToolchain());
            message("Downloaded " + (found ? found->id : std::string("the debugger")) + ".");
            if (retry)
                retry();
        } else {
            debugDownloadFailed_ = true;
            if (!error.empty())
                message("Couldn't download the debugger: " + error);
        }
    };
    debugs_->onChange = [this] {
        showDebug();
        showBuildTarget();
    };
    debugs_->onLocation = [this] { showExecutionPoint(); };
    debugs_->onBreakpoints = [this] { showBreakpoints(); };
    debugView_->onFrame = [this](int index) { debugs_->selectFrame(index); };
    debugView_->onThread = [this](int id) { debugs_->selectThread(id); };
    debugView_->onToggle = [this](const std::string& path) { debugs_->toggle(path); };
    debugView_->onBreakpointOpen = [this](const std::string& key) { openBreakpoint(key); };
    debugView_->onBreakpointEdit = [this](const std::string& key) { editBreakpoint(key); };
    debugView_->onBreakpointEnable = [this](const std::string& key, bool enabled) { enableBreakpoint(key, enabled); };
    debugView_->onBreakpointRemove = [this](const std::string& key) { removeBreakpoint(key); };
    debugView_->onAddFunctionBreakpoint = [this] { editFunctionBreakpoint({}); };
    debugView_->onAddWatch = [this](const std::string& expression) { addWatch(expression); };
    debugView_->onRemoveWatch = [this](int index) {
        debugs_->removeWatch(std::size_t(index));
        saveSessionNow();
    };
    debugView_->onEditWatch = [this](int index) { editWatch(index); };
    debugView_->onSetValue = [this](const std::string& path) { setValue(path); };
    insight_->debugHover = [this](EditorTab& tab, std::size_t offset, std::function<void(const std::string&)> show) {
        return debugHover(tab, offset, std::move(show));
    };
    debugView_->onRemoveAllBreakpoints = [this] { removeAllBreakpoints(); };
    debugView_->console().onInput = [this](const std::string& text) { debugs_->evaluate(text); };
    testsView_->onRun = [this](const std::vector<std::string>&) { startTests(testsView_->selectedNames(*tests_)); };
    testsView_->onOpen = [this](const BuildProblem& problem) { openProblem(problem); };
    cmake_->onChange = [this] {
        cmakeView_->showTrust(cmake_->state() == CMakeProjects::State::Untrusted,
                              cmake_->kind() == CMakeProjects::Kind::Makefile);
        showCMakeProfiles();
        runs_->modelChanged();
        showBuildTarget();
        builds_->cmakeChanged();
        // Each configure's tests
        if (cmake_->state() == CMakeProjects::State::Ready && cmake_->runs() != testsListedAfter_) {
            testsListedAfter_ = cmake_->runs();
            tests_->discover();
        }
    };
    builds_->onStart = [this] { buildView_->clear(); };
    builds_->onLine = [this](const std::string& text, int index) {
        std::string tone;
        bool clickable = false;
        if (index >= 0) {
            const BuildProblem& p = builds_->problems()[index];
            tone = p.severity == BuildProblem::Severity::Error     ? "error"
                   : p.severity == BuildProblem::Severity::Warning ? "warning"
                                                                   : "note";
            clickable = !p.file.empty();
        } else if (text.rfind("FAILED:", 0) == 0 || text.rfind("ninja: build stopped", 0) == 0 ||
                   text.find(" failed in ") != std::string::npos) {
            tone = "error";
        } else if (text.find(" finished in ") != std::string::npos) {
            tone = "success";
        }
        buildView_->addLine(text, index, tone, clickable);
    };
    builds_->onMessage = [this](const std::string& text) { message(text); };
    builds_->onChange = [this] {
        // Stop Build stops a run that waited for it
        if (runs_->state() == Runs::State::Building && builds_->state() == Builds::State::Stopped)
            runs_->stop();
        showBuildTarget();
    };
    builds_->onFinished = [this](bool ok) {
        tools_->setBadge("build", !tools_->visible("build"));
        status(builds_->title() + (ok ? " finished" : " failed") + ": " + std::to_string(builds_->errors()) +
               (builds_->errors() == 1 ? " error, " : " errors, ") + std::to_string(builds_->warnings()) +
               (builds_->warnings() == 1 ? " warning" : " warnings"));
        // A failed build shows its first error
        if (!ok && !tools_->visible("build"))
            tools_->show("build", false);
        runs_->buildFinished(ok);
        tests_->buildFinished(ok);
        debugs_->buildFinished(ok);
        // A build can add tests (gtest_discover_tests lists them then)
        if (ok)
            tests_->discover();
        // A Gradle or Maven test run: its reports, failed or not (a failed test fails the build), shown over the
        // Build window
        if (javaTestsPending_) {
            javaTestsPending_ = false;
            readJavaTestResults();
        }
    };
    buildView_->onOpen = [this](int index) {
        if (index >= 0 && std::size_t(index) < builds_->problems().size())
            openProblem(builds_->problems()[index]);
    };
    runs_->onStart = [this] { runView_->clear(); };
    runs_->onLine = [this](const std::string& text, int index) {
        std::string tone;
        if (index >= 0) {
            const BuildProblem& p = runs_->problems()[index];
            tone = p.severity == BuildProblem::Severity::Error     ? "error"
                   : p.severity == BuildProblem::Severity::Warning ? "warning"
                                                                   : "note";
        } else if (index == -2) {
            tone = "echo";
        } else if (text.rfind("Process finished with exit code ", 0) == 0) {
            tone = text == "Process finished with exit code 0" ? "note" : "error";
        } else if (text.rfind("$ ", 0) == 0 || text == "Stopped.") {
            tone = "note";
        }
        runView_->addLine(text, index, tone, index >= 0);
    };
    runs_->onMessage = [this](const std::string& text) { message(text); };
    runs_->onChange = [this] {
        runView_->setInputEnabled(runs_->acceptsInput());
        showBuildTarget();
    };
    runs_->onExited = [this](int code) {
        tools_->setBadge("run", !tools_->visible("run"));
        status(runs_->current() + " exited with code " + std::to_string(code));
    };
    runView_->onOpen = [this](int index) {
        if (index >= 0 && std::size_t(index) < runs_->problems().size())
            openProblem(runs_->problems()[index]);
    };
    runView_->onInput = [this](const std::string& line) {
        if (!runs_->input(line))
            status("The program isn't reading its input");
    };
    refactoring_->onUsages = [this](const std::string& title, std::vector<FileMatches> files) {
        findInFiles_->showResults(title, root_, std::move(files));
    };
    servers_->onApplyEdit = [this](const nlohmann::json& edit, bool utf8, LspClient::ApplyReply reply) {
        const Refactoring::Applied applied = refactoring_->applyWorkspaceEdit(edit, utf8);
        if (!applied.ok && !applied.error.empty())
            message("Couldn't apply the language server's change: " + applied.error);
        reply(applied.ok, applied.error);
    };
    insight_->onNavigate = [this](const fs::path& file, LspPosition position, bool utf8) { goTo(file, position, utf8); };
    listen(document_->GetElementById("status-lsp"), Rml::EventId::Click,
           [this](Rml::Event& event) { serverMenu(event.GetCurrentElement()); });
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
    // Once a day at most, a little after starting, so it never slows the start (UpdateCheck.cpp)
    updateUrl_ = kUpdateUrl;
    timers_->after(std::chrono::seconds(10), [this] {
        if (settings_.getFromUser("updates.check", true) &&
            updateCheckDue(UpdateState::load(dataDir_ / "updates.json"), std::int64_t(std::time(nullptr))))
            checkForUpdates(false);
    });
    // Code extensions run in a sandbox each; what they ask for happens here, on the UI thread
    ExtensionServices services;
    services.post = [this](std::function<void()> task) { app_.post(std::move(task)); };
    services.log = [this](const std::string& ext, ExtensionLevel level, const std::string& text) {
        extensionLog_->addLine("[" + ext + "] " + text, -1,
                               level == ExtensionLevel::Error     ? "error"
                               : level == ExtensionLevel::Warning ? "warning"
                                                                  : "",
                               false);
    };
    services.showMessage = [this](const std::string& ext, ExtensionLevel, const std::string& text) {
        message(extensionName(ext) + ": " + text);
    };
    services.registerCommand = [this](const std::string& ext, const std::string& id, const std::string& title) {
        // Never one of CodeMan's own, or another extension's: a pack whose id is "file" mustn't replace file.save
        const auto owner = extensionCommands_.find(id);
        if (owner != extensionCommands_.end() ? owner->second != ext : commands_.find(id) != nullptr) {
            extensionLog_->addLine("[" + ext + "] can't add command " + id + ": it's taken", -1, "error", false);
            return;
        }
        extensionCommands_[id] = ext;
        commands_.add({id, title, extensionName(ext), [this, ext, id] { extensions_->runCommand(ext, id); },
                       [this, ext] { return extensions_->state(ext) == ExtensionHost::State::Running; }});
    };
    services.executeCommand = [this](const std::string& ext, const std::string& id) {
        if (!extensionMayRun(ext, id)) {
            extensionLog_->addLine("[" + ext + "] may not run " + id, -1, "warning", false);
            return false;
        }
        return commands_.run(id);
    };
    services.root = [this]() -> std::optional<std::string> {
        if (!hasProject())
            return std::nullopt;
        return root_.generic_string();
    };
    services.readFile = [this](const std::string& ext, const std::string& path, std::string& text) {
        fs::path file;
        if (std::string error = extensionPath(ext, path, file, false); !error.empty())
            return error;
        if (const EditorTab* tab = editors_->find(file)) {
            text = tab->editor->buffer().text();
            return std::string();
        }
        std::error_code ec;
        if (!fs::is_regular_file(file, ec))
            return "no file " + file.generic_string();
        // More than an extension's memory could take, read on this thread for nothing
        if (fs::file_size(file, ec) > (32u << 20))
            return file.generic_string() + " is too big to read (over 32 MB)";
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
        return in.bad() ? "can't read " + file.generic_string() : std::string();
    };
    services.writeFile = [this](const std::string& ext, const std::string& path, const std::string& text) {
        fs::path file;
        if (std::string error = extensionPath(ext, path, file, true); !error.empty())
            return error;
        // An open document changes in its editor, where it can be undone
        if (EditorTab* tab = editors_->find(file)) {
            if (tab->editor->readOnly())
                return file.generic_string() + " is read-only";
            const std::size_t length = tab->editor->buffer().length();
            tab->editor->model().apply({{0, length, text}});
            return std::string();
        }
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        // Checked again now the folders are there, and never through a link at the end
        fs::path checked;
        if (std::string error = extensionPath(ext, file.parent_path().generic_string(), checked, true); !error.empty())
            return error;
        const bool anywhere = extensions_->permissions(ext) & PermissionFiles;
        if (!anywhere && fs::is_symlink(fs::symlink_status(file, ec)))
            return "extensions can't write through a link: " + file.generic_string();
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        return out ? std::string() : "can't write " + file.generic_string();
    };
    services.listDir = [this](const std::string& ext, const std::string& path, std::vector<ExtensionDirEntry>& entries) {
        fs::path dir;
        if (std::string error = extensionPath(ext, path, dir, false); !error.empty())
            return error;
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            return "no folder " + dir.generic_string();
        for (const fs::directory_entry& entry : fs::directory_iterator(dir, ec))
            entries.push_back({entry.path().filename().string(), entry.is_directory(ec)});
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        return ec ? "can't list " + dir.generic_string() : std::string();
    };
    services.documents = [this] {
        std::vector<std::string> paths;
        for (int group = 0; group < editors_->groupCount(); ++group)
            for (const EditorTab* tab : editors_->tabs(group))
                paths.push_back(tab->path.generic_string());
        return paths;
    };
    services.selection = [this]() -> std::optional<ExtensionSelection> {
        const EditorTab* tab = editors_->active();
        if (!tab)
            return std::nullopt;
        const TextBuffer& buffer = tab->editor->buffer();
        auto position = [&](std::size_t offset) {
            const std::size_t line = buffer.lineOf(offset);
            return ExtensionPosition{std::uint32_t(line), std::uint32_t(offset - buffer.lineStart(line))};
        };
        const Selection& primary = tab->editor->model().primary();
        return ExtensionSelection{tab->path.generic_string(), position(primary.anchor), position(primary.caret)};
    };
    services.open = [this](const std::string& ext, const std::string& path, std::optional<std::uint32_t> line) {
        fs::path file;
        if (std::string error = extensionPath(ext, path, file, false); !error.empty())
            return error;
        std::error_code ec;
        if (!fs::is_regular_file(file, ec) && !editors_->find(file))
            return "no file " + file.generic_string();
        openAtLine(file, line.value_or(0), {});
        return editors_->find(file) ? std::string() : "can't open " + file.generic_string();
    };
    services.applyEdits = [this](const std::string& ext, const std::string& path, const std::vector<ExtensionEdit>& edits) {
        fs::path file;
        if (std::string error = extensionPath(ext, path, file, true); !error.empty())
            return error;
        EditorTab* tab = editors_->find(file);
        if (!tab)
            tab = editors_->open(file, -1, false);
        if (!tab)
            return "can't open " + file.generic_string();
        if (tab->editor->readOnly())
            return file.generic_string() + " is read-only";
        const TextBuffer& buffer = tab->editor->buffer();
        std::vector<TextEdit> changes;
        for (const ExtensionEdit& edit : edits) {
            TextEdit change{0, 0, edit.text};
            if (!extensionOffset(buffer, edit.start, change.from) || !extensionOffset(buffer, edit.end, change.to))
                return std::string("an edit is past the end of the text");
            if (change.to < change.from)
                return std::string("an edit ends before it starts");
            changes.push_back(std::move(change));
        }
        std::sort(changes.begin(), changes.end(), [](const TextEdit& a, const TextEdit& b) { return a.from < b.from; });
        for (std::size_t i = 1; i < changes.size(); ++i)
            if (changes[i].from < changes[i - 1].to)
                return std::string("edits overlap");
        if (!changes.empty())
            tab->editor->model().apply(std::move(changes));
        return std::string();
    };
    services.setStatus = [this](const std::string& ext, const std::string& id, const std::string& text,
                                const std::string& tooltip, const std::optional<std::string>& command) {
        setExtensionStatus(ext, id, text, tooltip, command);
    };
    services.quickPick = [this](const std::string&, const std::string& title, const std::vector<std::string>& items,
                                ExtensionReply<std::optional<std::uint32_t>> reply) {
        auto source = [items, reply](const std::string& query) {
            std::vector<std::pair<int, QuickItem>> found;
            for (std::size_t i = 0; i < items.size(); ++i) {
                const FuzzyMatch match = fuzzyMatch(query, items[i]);
                if (!query.empty() && !match.matched)
                    continue;
                QuickItem item{.text = items[i], .positions = match.positions,
                               .run = [reply, i] { reply(std::uint32_t(i)); }};
                found.emplace_back(query.empty() ? -int(i) : match.score, std::move(item));
            }
            std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::vector<QuickItem> out;
            for (auto& [score, item] : found)
                out.push_back(std::move(item));
            return out;
        };
        quick_.open(title, "Type to filter", std::move(source), {}, [reply] { reply(std::nullopt); });
    };
    services.input = [this](const std::string&, const std::string& title, const std::string& placeholder,
                            const std::string& value, ExtensionReply<std::optional<std::string>> reply) {
        auto field = std::make_shared<tmui::TextField>();
        tmui::Dialog dialog = tmui::Dialog::open(
            app_.context(), {.title = title, .maxWidth = 420.f, .dismissOnOutsideClick = false,
                             .onDismiss = [reply] { reply(std::nullopt); }});
        Rml::Element* content = dialog.content();
        if (!content) {
            reply(std::nullopt);
            return;
        }
        *field = tmui::TextField(content, {.placeholder = placeholder, .value = value});
        auto ok = [field, dialog, reply]() mutable {
            reply(field->value());
            dialog.close();
        };
        field->onSubmit([ok](const std::string&) mutable { ok(); });
        dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog, reply]() mutable {
            reply(std::nullopt);
            dialog.close();
        });
        dialog.addAction("OK", {.variant = tmui::Variant::Primary}, ok);
        field->focus();
    };
    services.started = [this](const std::string& ext) {
        if (extensionTrouble_.erase(ext))
            renderExtensionManager();
        extensionLog_->addLine("[" + ext + "] started", -1, "success", false);
    };
    services.registerLanguageServer = [this](const std::string& ext, const ExtensionLanguageServer& s) -> std::string {
        if (!(extensions_->permissions(ext) & PermissionProcess))
            return "the extension doesn't have the process permission";
        for (const std::string& language : s.languages)
            if (!packRegistry().language(language))
                return "there's no language " + language;
        LanguageServerDef def;
        def.id = s.id;
        def.name = s.name;
        def.languages = s.languages;
        def.command = s.command;
        def.pack = ext;
        try {
            if (!s.initializationOptions.empty())
                def.initializationOptions = nlohmann::json::parse(s.initializationOptions);
            if (!s.settings.empty())
                def.settings = nlohmann::json::parse(s.settings);
        } catch (const nlohmann::json::exception& e) {
            return std::string("not JSON: ") + e.what();
        }
        // Whatever served those languages lets go of their files: the new one serves them
        for (const std::string& id : servers_->ids()) {
            const LanguageServerDef* old = packRegistry().server(id);
            const bool overlaps = old && std::any_of(old->languages.begin(), old->languages.end(), [&](const auto& l) {
                return std::find(s.languages.begin(), s.languages.end(), l) != s.languages.end();
            });
            if (!old || old->id == s.id || overlaps)
                servers_->forget(id);
        }
        packRegistry().addServer(std::move(def));
        extensionServers_[s.id] = ext;
        extensionLog_->addLine("[" + ext + "] language server " + s.name + " for " + s.languages.front() +
                                   (s.languages.size() > 1 ? " and more" : ""),
                               -1, "", false);
        reopenForLanguages(s.languages);
        return {};
    };
    services.registerDebugAdapter = [this](const std::string& ext, const ExtensionDebugAdapter& adapter) -> std::string {
        if (!(extensions_->permissions(ext) & PermissionProcess))
            return "the extension doesn't have the process permission";
        extensionAdapters_[adapter.id] = {ext, adapter};
        return {};
    };
    services.startDebugging = [this](const std::string& ext, const std::string& id, const std::string& name,
                                     const std::string& configuration) -> std::string {
        if (!(extensions_->permissions(ext) & PermissionProcess))
            return "the extension doesn't have the process permission";
        const auto it = extensionAdapters_.find(id);
        if (it == extensionAdapters_.end() || it->second.ext != ext)
            return "there's no debug adapter " + id + ": add it first";
        nlohmann::json launch;
        try {
            launch = nlohmann::json::parse(configuration);
        } catch (const nlohmann::json::exception& e) {
            return std::string("the configuration isn't JSON: ") + e.what();
        }
        if (!launch.is_object())
            return "the configuration must be a JSON object";
        const ExtensionDebugAdapter& adapter = it->second.adapter;
        if (!hasProject())
            return "open a project to debug in";
        const fs::path dir = root_;
        if (!debugs_->debugWith(name.empty() ? adapter.name : name, dir,
                                DebugAdapter{DebugAdapter::Kind::Other, adapter.id, adapter.command, 0}, std::move(launch),
                                adapter.name))
            return adapter.name + " didn't start";
        tools_->show("debug", false);
        return {};
    };
    services.setPanel = [this](const std::string& ext, const std::string& id, std::shared_ptr<const PanelNode> markup,
                               const nlohmann::json& data) -> std::string {
        const auto owner = extensionWindows_.find(id);
        const auto panel = extensionPanels_.find(id);
        if (owner == extensionWindows_.end() || owner->second != ext || panel == extensionPanels_.end())
            return "there's no tool window " + id + ": declare it in the manifest's \"toolWindows\"";
        return panel->second->set(std::move(markup), data);
    };
    services.updatePanel = [this](const std::string& ext, const std::string& id, const nlohmann::json& data) -> std::string {
        const auto owner = extensionWindows_.find(id);
        const auto panel = extensionPanels_.find(id);
        if (owner == extensionWindows_.end() || owner->second != ext || panel == extensionPanels_.end())
            return "there's no tool window " + id + ": declare it in the manifest's \"toolWindows\"";
        return panel->second->update(data);
    };
    services.stopped = [this](const std::string& ext, const std::string& why) {
        removeExtensionStatus(ext);
        if (!why.empty()) {
            extensionTrouble_[ext] = why;
            renderExtensionManager();
        }
        extensionPanelsMessage(ext, extensionName(ext) + " isn't running",
                               why.empty() ? "It was stopped. Restart Extensions starts it again." : why);
        removeExtensionServers(ext);
        extensionLog_->addLine("[" + ext + "] stopped" + (why.empty() ? "" : ": " + why), -1, why.empty() ? "" : "error",
                               false);
        if (!why.empty())
            message(extensionName(ext) + " stopped: " + why, "Show Log", [this] {
            setExtensionsView("Log");
            tools_->show("extensions");
        });
    };
    extensions_ = std::make_unique<ExtensionHost>(std::move(services));
    // The user's packs, after the built-in ones; first what an install or a removal left half done
    extensionsDir_ = dataDir_ / "extensions";
    cleanUp(extensionsDir_);
    loadExtensions(extensionsDir_);
    renderExtensionManager();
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
    Rml::Element* search = document_->GetElementById("search-button");
    Rml::Element* gear = document_->GetElementById("settings-button");
    Rml::Element* mainMenu = document_->GetElementById("main-menu-button");
    Rml::Element* projectWidget = document_->GetElementById("project-widget");
    listen(search, Rml::EventId::Click, [this](Rml::Event&) { searchEverywhere(); });
    listen(gear, Rml::EventId::Click, [this](Rml::Event&) { showSettings(); });
    listen(mainMenu, Rml::EventId::Click, [this, mainMenu](Rml::Event&) { openMainMenu(mainMenu); });
    listen(projectWidget, Rml::EventId::Click, [this, projectWidget](Rml::Event&) { openProjectMenu(projectWidget); });
    tooltips_->attach(search, [] { return std::string("Search Everywhere   Double Shift"); }, Tooltips::Side::Below);
    tooltips_->attach(gear, [this] { return "Settings   " + keymap_.shortcutText("app.settings"); }, Tooltips::Side::Below);
    tooltips_->attach(mainMenu, [] { return std::string("Main Menu"); }, Tooltips::Side::Below);
    tooltips_->attach(projectWidget, [] { return std::string("Recent Projects"); }, Tooltips::Side::Below);
    // The build target and Build, in the top bar's run slot
    Rml::Element* run = document_->GetElementById("topbar-run");
    run->SetInnerRML("<div id=\"build-target\" class=\"cm-topbar-widget cm-hidden\">"
                     "<svg class=\"cm-widget-icon\" src=\"codeman://icons/file-cmake.svg\"/>"
                     "<span id=\"build-target-name\" class=\"tm-label\"/>"
                     "<svg class=\"cm-widget-chevron\" src=\"tm://icons/chevron-down.svg\"/></div>");
    Rml::Element* target = document_->GetElementById("build-target");
    listen(target, Rml::EventId::Click, [this, target](Rml::Event&) { openBuildTargetMenu(target); });
    tooltips_->attach(target, [this] { return std::string(javaRunMode() ? "Run Configuration" : "Build Target"); },
                      Tooltips::Side::Below);
    tmui::IconButtonOptions small{.variant = tmui::Variant::Ghost, .size = tmui::Size::Small};
    tmui::IconButton buildButton(run, "codeman://icons/build.svg", "Build", small);
    buildButton.element()->SetId("build-button");
    buildButton.onClick([this] { commands_.run("build.build"); });
    tooltips_->attach(buildButton.element(), [this] { return "Build   " + keymap_.shortcutText("build.build"); },
                      Tooltips::Side::Below);
    tmui::IconButton runButton(run, "codeman://icons/run.svg", "Run", small);
    runButton.element()->SetId("run-button");
    runButton.onClick([this] { commands_.run("run.run"); });
    tooltips_->attach(runButton.element(), [this] {
        if (javaRunMode())
            return "Run '" + javaRunLabel(javaRunChoice()) + "'   " + keymap_.shortcutText("run.run");
        const RunConfiguration* config = runs_->selected();
        return (config ? "Run '" + config->name + "'" : std::string("Run")) + "   " + keymap_.shortcutText("run.run");
    }, Tooltips::Side::Below);
    tmui::IconButton debugButton(run, "codeman://icons/debug.svg", "Debug", small);
    debugButton.element()->SetId("debug-button");
    debugButton.onClick([this] { commands_.run("debug.debug"); });
    tooltips_->attach(debugButton.element(), [this] {
        const RunConfiguration* config = runs_->selected();
        return (config ? "Debug '" + config->name + "'" : std::string("Debug")) + "   " + keymap_.shortcutText("debug.debug");
    }, Tooltips::Side::Below);
    tmui::IconButton stopButton(run, "codeman://icons/stop.svg", "Stop", small);
    stopButton.element()->SetId("build-stop-button");
    stopButton.onClick([this] { commands_.run("run.stop"); });
    tooltips_->attach(stopButton.element(), [this] { return "Stop   " + keymap_.shortcutText("run.stop"); },
                      Tooltips::Side::Below);
    showBuildTarget();
    listen(document_->GetElementById("open-folder"), Rml::EventId::Click, [this](Rml::Event&) { pickFolder(); });
    listen(document_->GetElementById("new-project"), Rml::EventId::Click, [this](Rml::Event&) { showNewProject(); });
    listen(document_->GetElementById("status-breadcrumb"), Rml::EventId::Click, [this](Rml::Event& event) {
        for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
            if (const Rml::Variant* path = e->GetAttribute("data-path")) {
                setProjectVisible(true);
                if (project_->reveal(fs::path(path->Get<Rml::String>())))
                    project_->focus();
                return;
            }
    });
    listen(document_->GetElementById("status-branch"), Rml::EventId::Click, [this](Rml::Event&) { showBranches(); });
    listen(document_->GetElementById("status-jdk"), Rml::EventId::Click, [this](Rml::Event&) { chooseJdk(); });
    for (const char* id : {"status-ending", "status-encoding", "status-caret", "status-readonly"})
        listen(document_->GetElementById(id), Rml::EventId::Click, [this, id](Rml::Event& event) {
            statusMenu(id, event.GetCurrentElement());
        });

    showWelcome();
}

Workbench::~Workbench()
{
    alive_.reset();
    // An install's git or copy stops: its thread posts to what's going
    if (installJob_)
        installJob_->cancel();
    if (installThread_.joinable())
        installThread_.join();
    for (auto* cancel : {&jdkCancel_, &jdkListCancel_})
        if (*cancel)
            **cancel = true;
    if (jdkThread_.joinable())
        jdkThread_.join();
    if (jdkListThread_.joinable())
        jdkListThread_.join();
    if (updateCancel_)
        *updateCancel_ = true;
    if (updateThread_.joinable())
        updateThread_.join();
    if (buildToolCancel_)
        *buildToolCancel_ = true;
    if (buildToolThread_.joinable())
        buildToolThread_.join();
    if (wrapperCancel_)
        *wrapperCancel_ = true;
    if (wrapperThread_.joinable())
        wrapperThread_.join();
    // Extensions stop first: what they ask for reaches into everything else
    extensions_.reset();
    // The servers go first, before the tabs they follow and before what asked them things: stopping a server fails
    // the requests still waiting, and their handlers (on the server's reader thread) reach into the objects that
    // made them. Those post their results, which find the objects gone and do nothing
    servers_.reset();
    annotations_.reset();
    refactoring_.reset();
    completion_.reset();
    insight_.reset();
    findInFiles_.reset();
    if (scanThread_.joinable())
        scanThread_.join();
    symbolCancel_->store(true);
    if (symbolThread_.joinable())
        symbolThread_.join();
}

// --- Extensions ---

void Workbench::loadExtensions(const fs::path& dir)
{
    PackRegistry& packs = packRegistry();
    const std::size_t knownErrors = packs.errors().size();
    const std::size_t known = packs.packs().size();
    packs.addFolder(dir, [this](const std::string& id) { return !extensionEnabled(id); });
    for (std::size_t i = knownErrors; i < packs.errors().size(); ++i) {
        message("Extension: " + packs.errors()[i], "Show Log", [this] {
            setExtensionsView("Log");
            tools_->show("extensions");
        });
        extensionLog_->addLine(packs.errors()[i], -1, "error", false);
    }
    // Copied: starting one can't change the list, but the ids are kept apart from it anyway
    std::vector<std::string> code;
    for (std::size_t i = known; i < packs.packs().size(); ++i)
        if (!packs.packs()[i].main.empty())
            code.push_back(packs.packs()[i].id);
    for (const std::string& id : code) {
        for (const PackInfo& p : packs.packs())
            if (p.id == id) {
                addDeclaredCommands(p);
                addDeclaredToolWindows(p);
            }
        startCodeExtension(id);
    }
}

void Workbench::startCodeExtension(const std::string& id)
{
    const PackInfo* pack = nullptr;
    for (const PackInfo& p : packRegistry().packs())
        if (p.id == id)
            pack = &p; // the last one wins, as for languages
    if (!pack || pack->main.empty())
        return;
    if (!extensionEnabled(id)) {
        extensions_->stop(id);
        extensionPanelsMessage(id, pack->name + " is off", "extensions." + id + ".enabled is false in the settings.");
        extensionLog_->addLine("[" + id + "] off in settings (extensions." + id + ".enabled)", -1, "", false);
        return;
    }
    const fs::path file = pack->folder / fs::path(pack->main);
    std::ifstream in(file, std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>(in), {});
    if (!in.good() && !in.eof()) {
        message(pack->name + ": can't read " + file.string(), "Show Log", [this] {
            setExtensionsView("Log");
            tools_->show("extensions");
        });
        return;
    }
    // What it asks for and the user hasn't answered: asked first, and it starts after
    std::vector<std::string> unanswered;
    for (const std::string& name : pack->permissions)
        if (!permissionAnswer(id, name))
            unanswered.push_back(name);
    if (!unanswered.empty() && !permissionsPostponed_.count(id)) {
        askExtensionPermissions(id, std::move(unanswered));
        return;
    }
    const std::uint32_t granted = grantedPermissions(*pack);
    std::string allowed;
    for (std::size_t i = 0; i < std::size(permissionNames); ++i)
        if (granted & (1u << i))
            allowed += (allowed.empty() ? "" : ", ") + std::string(permissionNames[i]);
    extensionLog_->addLine("[" + id + "] starting " + file.string() + (allowed.empty() ? "" : ", allowed " + allowed), -1,
                           "", false);
    extensionPanelsMessage(id, "Starting " + pack->name + "\u2026", "");
    extensions_->start(id, std::move(bytes), granted, pack->folder.string());
    // Already showing: it hears so once it's running (its activate comes first in its queue)
    for (const auto& [window, ext] : extensionWindows_)
        if (ext == id && tools_->visible(window))
            extensions_->panelEvent(id, window, "shown", "");
}

void Workbench::addDeclaredToolWindows(const PackInfo& pack)
{
    const std::string ext = pack.id;
    for (const PackToolWindow& w : pack.toolWindows) {
        const auto owner = extensionWindows_.find(w.id);
        if (owner != extensionWindows_.end()) {
            if (owner->second != ext)
                extensionLog_->addLine("[" + ext + "] can't add tool window " + w.id + ": it's taken", -1, "error", false);
            continue; // its own, from before: kept, with its place
        }
        if (tools_->has(w.id) || commands_.find("view.tool." + w.id)) {
            extensionLog_->addLine("[" + ext + "] can't add tool window " + w.id + ": it's taken", -1, "error", false);
            continue;
        }
        extensionWindows_[w.id] = ext;
        const Dock dock = w.dock == "left" ? Dock::Left : w.dock == "bottom" ? Dock::Bottom : Dock::Right;
        const std::string id = w.id;
        tools_->add({.id = id,
                     .title = w.title,
                     .icon = w.icon,
                     .dock = dock,
                     .command = "view.tool." + id,
                     .create =
                         [this, ext, id, name = pack.name](Rml::Element* content) {
                             auto panel = std::make_unique<ExtensionPanel>(
                                 content, [this, ext, id](const std::string& event, const std::string& value, bool merge) {
                                     extensions_->panelEvent(ext, id, event, value, merge);
                                 });
                             panel->showMessage("Starting " + name + "\u2026", "");
                             extensionPanels_[id] = std::move(panel);
                         },
                     .restore = true});
        const bool kitIcon = w.icon.find('/') == std::string::npos;
        commands_.add({"view.tool." + id, w.title, "View", [this, id] { tools_->activate(id); }, {},
                       kitIcon ? w.icon : std::string("tool")});
    }
}

void Workbench::extensionPanelsMessage(const std::string& ext, const std::string& title, const std::string& text)
{
    for (const auto& [id, owner] : extensionWindows_)
        if (owner == ext)
            if (const auto panel = extensionPanels_.find(id); panel != extensionPanels_.end())
                panel->second->showMessage(title, text);
}

void Workbench::extensionWindowsChanged()
{
    if (!extensions_)
        return;
    for (const auto& [id, ext] : extensionWindows_) {
        const bool visible = tools_->visible(id);
        if (visible == extensionWindowsShown_.count(id) > 0)
            continue;
        if (visible)
            extensionWindowsShown_.insert(id);
        else
            extensionWindowsShown_.erase(id);
        extensions_->panelEvent(ext, id, visible ? "shown" : "hidden", "");
    }
}

std::optional<bool> Workbench::permissionAnswer(const std::string& ext, const std::string& name) const
{
    // The user's own settings: a project's could otherwise grant an extension anything
    const nlohmann::json all = settings_.userValue("extensions.permissions");
    if (!all.is_object())
        return std::nullopt;
    const auto it = all.find(ext);
    if (it == all.end() || !it->is_object())
        return std::nullopt;
    const auto answer = it->find(name);
    if (answer == it->end() || !answer->is_boolean())
        return std::nullopt;
    return answer->get<bool>();
}

void Workbench::setPermissionAnswers(const std::string& ext, const std::vector<std::string>& names, bool allow)
{
    nlohmann::json all = settings_.userValue("extensions.permissions");
    if (!all.is_object())
        all = nlohmann::json::object();
    if (!all[ext].is_object())
        all[ext] = nlohmann::json::object();
    for (const std::string& name : names)
        all[ext][name] = allow;
    if (!settings_.set("extensions.permissions", all))
        message("Couldn't save the answer in your settings: you'll be asked again", "", {});
}

std::uint32_t Workbench::grantedPermissions(const PackInfo& pack) const
{
    std::uint32_t bits = 0;
    for (const std::string& name : pack.permissions)
        if (permissionAnswer(pack.id, name).value_or(false))
            bits |= permissionBit(name);
    return bits;
}

/** What a permission lets an extension do, for the user deciding */
std::string permissionMeaning(const std::string& name)
{
    if (name == "files")
        return "Read and change any of your files, not only this project's, and the ones the build and git run";
    if (name == "process")
        return "Run programs on this computer, such as language servers and debug adapters. A program can do "
               "anything you can";
    if (name == "network")
        return "Connect to the internet";
    if (name == "commands")
        return "Run any of CodeMan's commands, such as Build, Push and Trust Project";
    return name;
}

void Workbench::askExtensionPermissions(const std::string& id, std::vector<std::string> names)
{
    for (const auto& [queued, list] : permissionAsks_)
        if (queued == id)
            return;
    permissionAsks_.emplace_back(id, std::move(names));
    if (!askingPermissions_)
        showNextPermissionAsk();
}

void Workbench::showNextPermissionAsk()
{
    if (permissionAsks_.empty()) {
        askingPermissions_ = false;
        return;
    }
    askingPermissions_ = true;
    auto [id, names] = permissionAsks_.front();
    permissionAsks_.pop_front();
    const std::string name = extensionName(id);
    // Answered once: closing the dialog after a button says nothing more
    auto answered = std::make_shared<bool>(false);
    auto answer = [this, id, names, answered](std::optional<bool> allow) {
        if (*answered)
            return;
        *answered = true;
        if (allow)
            setPermissionAnswers(id, names, *allow);
        else
            permissionsPostponed_.insert(id);
        startCodeExtension(id);
        // The next one after this dialog has gone
        app_.post([this] { showNextPermissionAsk(); });
    };
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(),
        {.title = "Allow " + name + " to do more?",
         .description = "The extension " + name + " asks to:",
         .maxWidth = 480.f,
         .dismissOnOutsideClick = false,
         .onDismiss = [answer] { answer(std::nullopt); }});
    if (Rml::Element* content = dialog.content()) {
        for (const std::string& permission : names)
            setText(addDiv(content, "tm-body cm-permission"), "\u2022 " + permissionMeaning(permission));
        setText(addDiv(content, "tm-caption tm-muted"),
                "Allow it only if you trust where it came from. You can change this with Extension Permissions, in "
                "the Tools menu.");
    }
    dialog.addAction("Don't Allow", {.variant = tmui::Variant::Secondary}, [answer, dialog]() mutable {
        answer(false);
        dialog.close();
    });
    dialog.addAction("Allow", {.variant = tmui::Variant::Primary}, [answer, dialog]() mutable {
        answer(true);
        dialog.close();
    });
}

void Workbench::showExtensionPermissions()
{
    struct Entry {
        std::string ext;
        std::string permission;
    };
    std::vector<Entry> entries;
    std::vector<std::string> texts;
    for (const PackInfo& pack : packRegistry().packs())
        for (const std::string& permission : pack.permissions) {
            const std::optional<bool> answer = permissionAnswer(pack.id, permission);
            entries.push_back({pack.id, permission});
            texts.push_back(pack.name + ": " + permission + " \u2014 " +
                            (!answer ? "not asked yet" : *answer ? "allowed" : "not allowed"));
        }
    if (entries.empty()) {
        message("No extension asks for permissions", "", {});
        return;
    }
    auto source = [this, entries, texts](const std::string& query) {
        std::vector<QuickItem> out;
        for (std::size_t i = 0; i < texts.size(); ++i) {
            const FuzzyMatch match = fuzzyMatch(query, texts[i]);
            if (!query.empty() && !match.matched)
                continue;
            const Entry entry = entries[i];
            out.push_back({.text = texts[i], .positions = match.positions, .run = [this, entry] {
                               // Choosing one turns it the other way, and the extension starts again with it
                               const bool allow = !permissionAnswer(entry.ext, entry.permission).value_or(false);
                               setPermissionAnswers(entry.ext, {entry.permission}, allow);
                               message(extensionName(entry.ext) + ": " + entry.permission +
                                           (allow ? " allowed" : " not allowed"),
                                       "", {});
                               startCodeExtension(entry.ext);
                           }});
        }
        return out;
    };
    quick_.open("Extension Permissions: choose one to change it", "Type to filter", std::move(source));
}

void Workbench::removeExtensionServers(const std::string& ext)
{
    std::vector<std::string> languages;
    for (auto it = extensionServers_.begin(); it != extensionServers_.end();) {
        if (it->second != ext) {
            ++it;
            continue;
        }
        if (const LanguageServerDef* def = packRegistry().server(it->first))
            languages.insert(languages.end(), def->languages.begin(), def->languages.end());
        servers_->forget(it->first);
        packRegistry().removeServer(it->first);
        it = extensionServers_.erase(it);
    }
    for (auto it = extensionAdapters_.begin(); it != extensionAdapters_.end();)
        it = it->second.ext == ext ? extensionAdapters_.erase(it) : std::next(it);
    if (!languages.empty())
        reopenForLanguages(languages);
}

void Workbench::reopenForLanguages(const std::vector<std::string>& languages)
{
    for (int group = 0; group < editors_->groupCount(); ++group)
        for (EditorTab* tab : editors_->tabs(group)) {
            const LanguageDef* language = packRegistry().forFile(tab->path);
            if (language && std::find(languages.begin(), languages.end(), language->id) != languages.end())
                servers_->opened(*tab);
        }
}

void Workbench::addDeclaredCommands(const PackInfo& pack)
{
    const std::string ext = pack.id;
    for (const PackCommand& c : pack.commands) {
        const auto owner = extensionCommands_.find(c.id);
        if (owner != extensionCommands_.end() ? owner->second != ext : commands_.find(c.id) != nullptr) {
            extensionLog_->addLine("[" + ext + "] can't add command " + c.id + ": it's taken", -1, "error", false);
            continue;
        }
        extensionCommands_[c.id] = ext;
        // Usable while it starts too: the call waits in its queue until it's activated
        commands_.add({c.id, c.title, pack.name, [this, ext, id = c.id] { extensions_->runCommand(ext, id); },
                       [this, ext] { return extensions_->state(ext) != ExtensionHost::State::Stopped; }});
        // A key someone already has keeps its command: the user's keymap and CodeMan's own come first
        if (!c.key.empty()) {
            const std::size_t before = keymap_.bindings().size();
            keymap_.bind(c.id, c.key);
            if (keymap_.bindings().size() == before)
                extensionLog_->addLine("[" + ext + "] " + c.id + ": can't read the key " + c.key, -1, "warning", false);
        }
        if (!c.menu.empty()) {
            const bool known = std::any_of(menus.begin(), menus.end(), [&](const auto& m) { return m.first == c.menu; });
            if (!known)
                extensionLog_->addLine("[" + ext + "] " + c.id + ": there's no menu " + c.menu, -1, "warning", false);
            else if (std::find(extensionMenuItems_.begin(), extensionMenuItems_.end(), std::pair(c.menu, c.id)) ==
                     extensionMenuItems_.end())
                extensionMenuItems_.emplace_back(c.menu, c.id);
        }
    }
}

bool Workbench::extensionMayRun(const std::string& ext, const std::string& id) const
{
    if (const auto owner = extensionCommands_.find(id); owner != extensionCommands_.end())
        return owner->second == ext;
    // Granted commands: any of CodeMan's
    if (extensions_ && (extensions_->permissions(ext) & PermissionCommands))
        return commands_.find(id) != nullptr;
    // A command that edits works on the focused editor, which may be any file (and autosave writes it): only one the
    // extension could write itself
    if (id.rfind("edit.", 0) == 0 || id == "code.reformat" || id == "code.autoIndent") {
        const EditorTab* tab = editors_->active();
        fs::path file;
        if (tab && !extensionPath(ext, tab->path.generic_string(), file, true).empty())
            return false;
    }
    // Commands that show, find, move or edit in the open editors: nothing that runs a program, changes git or settings,
    // trusts the project, or reads the clipboard into a file the extension could then read
    static const char* const prefixes[] = {"editor.", "find.", "navigate.", "view.", "edit."};
    static const char* const allowed[] = {"file.save", "file.saveAll", "project.reveal", "code.reformat",
                                          "code.autoIndent", "code.completion", "code.parameterInfo"};
    // Paste would put the clipboard in a file the extension reads; copy and cut, its text on the clipboard for the user
    // to paste into a terminal
    static const char* const denied[] = {"edit.paste", "edit.copy", "edit.cut", "view.toggleDark", "view.compact", "view.mainMenuBar",
                                         "view.toggleTerminal", "view.restoreToolButtons"};
    if (std::find(std::begin(denied), std::end(denied), id) != std::end(denied))
        return false;
    if (std::find(std::begin(allowed), std::end(allowed), id) != std::end(allowed))
        return true;
    return std::any_of(std::begin(prefixes), std::end(prefixes),
                       [&](const char* prefix) { return id.rfind(prefix, 0) == 0; });
}

std::string Workbench::extensionPath(const std::string& ext, const std::string& path, fs::path& out, bool write) const
{
    const fs::path given(path);
    if (path.empty() || !given.is_absolute())
        return "not an absolute path: " + path;
    // Granted files: anywhere the user can
    if (!ext.empty() && extensions_ && (extensions_->permissions(ext) & PermissionFiles)) {
        std::error_code ec;
        out = fs::weakly_canonical(given, ec).lexically_normal();
        return ec ? "can't reach " + path : std::string();
    }
    if (!hasProject())
        return "no project is open";
    // Links are followed: one in the project that leads out of it is outside it. A link that leads nowhere can't be
    // followed to see where it would write (weakly_canonical would take it for a new name), so it's refused
    std::error_code ec;
    fs::path prefix;
    for (const fs::path& part : given.lexically_normal()) {
        prefix /= part;
        const fs::file_status status = fs::symlink_status(prefix, ec);
        if (!ec && fs::is_symlink(status) && !fs::exists(prefix, ec))
            return path + " goes through a link that leads nowhere";
    }
    const fs::path file = fs::weakly_canonical(given, ec).lexically_normal();
    if (ec)
        return "can't reach " + path;
    const fs::path relative = file.lexically_relative(root_);
    if (relative.empty() || *relative.begin() == "..")
        return path + " isn't in the project";
    // Nothing written that git or the build acts on by itself, anywhere in it (a nested repository's too)
    if (write) {
        if (std::string error = protectedForExtensions(relative); !error.empty())
            return error;
        if (cmake_ && cmake_->watches(file))
            return "extensions can't write " + relative.filename().string() + ": changing it runs the build";
        // A build folder: its cache and build files run when the project next configures or builds. One CodeMan
        // knows of, or any that has a CMakeCache.txt
        if (cmake_)
            for (const CMakeProfile& profile : cmake_->profiles()) {
                const fs::path dir = fs::weakly_canonical(profile.buildDir, ec).lexically_normal();
                const fs::path inside = file.lexically_relative(dir);
                if (!ec && dir != root_ && !inside.empty() && *inside.begin() != "..")
                    return "extensions can't write in the build folder " + dir.filename().string();
            }
        for (fs::path dir = file.parent_path(); dir != root_ && dir.has_relative_path(); dir = dir.parent_path())
            if (fs::exists(dir / "CMakeCache.txt", ec))
                return "extensions can't write in the build folder " + dir.filename().string();
    }
    out = file;
    return {};
}

bool Workbench::extensionOffset(const TextBuffer& buffer, const ExtensionPosition& at, std::size_t& offset)
{
    if (at.line >= buffer.lineCount())
        return false;
    const std::size_t start = buffer.lineStart(at.line);
    if (start + at.column > buffer.lineEnd(at.line))
        return false;
    offset = start + at.column;
    return true;
}

void Workbench::extensionEvent(ExtensionEvent::Kind kind, const fs::path& path)
{
    // Tabs open and close before the host is made and after it's gone
    if (extensions_)
        extensions_->event({kind, path.generic_string()});
}

void Workbench::setExtensionStatus(const std::string& ext, const std::string& id, const std::string& text,
                                   const std::string& tooltip, const std::optional<std::string>& command)
{
    const std::string key = ext + "/" + id;
    auto it = extensionStatus_.find(key);
    if (text.empty()) {
        if (it != extensionStatus_.end()) {
            if (tooltips_->shownFor() == it->second.element)
                tooltips_->hide();
            it->second.element->GetParentNode()->RemoveChild(it->second.element);
            extensionStatus_.erase(it);
        }
        return;
    }
    if (it == extensionStatus_.end()) {
        Rml::Element* parent = document_->GetElementById("status-extensions");
        if (!parent)
            return;
        Rml::ElementPtr span = document_->CreateElement("span");
        span->SetClassNames("tm-caption tm-muted cm-status-button");
        Rml::Element* element = parent->AppendChild(std::move(span));
        it = extensionStatus_.emplace(key, ExtensionStatus{ext, element, {}, {}}).first;
        listen(element, Rml::EventId::Click, [this, key](Rml::Event&) {
            const auto found = extensionStatus_.find(key);
            if (found == extensionStatus_.end() || !found->second.command)
                return;
            const std::string& run = *found->second.command;
            if (extensionMayRun(found->second.ext, run))
                commands_.run(run);
            else
                extensionLog_->addLine("[" + found->second.ext + "] may not run " + run, -1, "warning", false);
        });
        tooltips_->attach(element, [this, key] {
            const auto found = extensionStatus_.find(key);
            return found == extensionStatus_.end() ? std::string() : found->second.tooltip;
        }, Tooltips::Side::Above);
    }
    setText(it->second.element, text);
    it->second.tooltip = tooltip;
    it->second.command = command;
}

void Workbench::removeExtensionStatus(const std::string& ext)
{
    for (auto it = extensionStatus_.begin(); it != extensionStatus_.end();)
        if (it->second.ext == ext) {
            if (tooltips_->shownFor() == it->second.element)
                tooltips_->hide();
            it->second.element->GetParentNode()->RemoveChild(it->second.element);
            it = extensionStatus_.erase(it);
        } else {
            ++it;
        }
}

std::string Workbench::extensionName(const std::string& id) const
{
    std::string name = id;
    for (const PackInfo& p : packRegistry().packs())
        if (p.id == id)
            name = p.name;
    return name;
}

// --- Commands, menus and keys ---

void Workbench::addCommands()
{
    auto editor = [this] { return editors_->active() ? editors_->active()->editor : nullptr; };
    auto haveEditor = [this] { return editors_->active() != nullptr; };
    auto haveProject = [this] { return hasProject(); };

    commands_.add({"file.newProject", "New Project…", "File", [this] { showNewProject(); }, {}, "plus"});
    commands_.add({"file.openFolder", "Open Folder…", "File", [this] { pickFolder(); }, {}, "folder"});
    commands_.add({"file.openRecent", "Open Recent", "File",
                   [this] {
                       Rml::Element* menus = document_->GetElementById("menus");
                       openRecentMenu(menus->IsClassSet("cm-hidden") ? document_->GetElementById("main-menu-button")
                                                                     : menus->GetChild(0));
                   },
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
    // Language servers
    commands_.add({"navigate.declaration", "Go to Declaration", "Navigate",
                   [this] {
                       if (EditorTab* tab = editors_->active(); tab && !insight_->gotoDefinition(*tab, tab->editor->caret()))
                           status("No language server for " + tab->language + " files");
                   },
                   haveEditor});
    commands_.add({"refactor.rename", "Rename…", "Refactor", [this] { refactoring_->rename(); }, writable});
    commands_.add({"navigate.findUsages", "Find Usages", "Navigate", [this] { refactoring_->findUsages(); }, haveEditor});
    commands_.add({"code.reformat", "Reformat Code", "Code", [this] { refactoring_->reformat(); }, writable});
    commands_.add({"code.autoIndent", "Auto-Indent Lines", "Code",
                   [this, editor] {
                       bool indented = false;
                       editor()->run([&](EditModel& m) { indented = m.autoIndentLines(); });
                       if (!indented)
                           status("No indentation rules for " + editors_->active()->language + " files, or the code there is broken");
                   },
                   writable});
    commands_.add({"code.showActions", "Show Context Actions", "Code", [this] { refactoring_->showActions(); }, haveEditor});
    commands_.add({"navigate.callHierarchy", "Call Hierarchy", "Navigate",
                   [this] {
                       hierarchy_->showCalls();
                       tools_->show("hierarchy", false); // the header names the mode
                   },
                   haveEditor});
    commands_.add({"navigate.typeHierarchy", "Type Hierarchy", "Navigate",
                   [this] {
                       hierarchy_->showTypes();
                       tools_->show("hierarchy", false);
                   },
                   haveEditor});
    commands_.add({"cmake.reload", "Reload CMake Project", "Build",
                   [this] {
                       cmake_->reload();
                       tools_->show("cmake", false);
                   },
                   [this] { return hasProject() && cmake_->kind() == CMakeProjects::Kind::CMake; },
                   "tm://icons/refresh-cw.svg"});
    commands_.add({"cmake.stop", "Stop CMake", "Build", [this] { cmake_->stop(); },
                   [this] { return cmake_->busy() && cmake_->kind() == CMakeProjects::Kind::CMake; }});
    commands_.add({"make.reload", "Reload Makefile Project", "Build",
                   [this] {
                       cmake_->reload();
                       tools_->show("cmake", false);
                   },
                   [this] { return hasProject() && cmake_->kind() == CMakeProjects::Kind::Makefile; },
                   "tm://icons/refresh-cw.svg"});
    commands_.add({"make.stop", "Stop Loading Makefile", "Build", [this] { cmake_->stop(); },
                   [this] { return cmake_->busy() && cmake_->kind() == CMakeProjects::Kind::Makefile; }});
    commands_.add({"cmake.toolchains", "Toolchains…", "Build", [this] { showToolchains(); }, {}});
    auto canBuild = [this] { return hasProject() && (cmake_->active() || javaBuild_.kind != JavaBuildKind::None); };
    commands_.add({"build.build", "Build", "Build", [this] { startBuild(BuildAction::Build); }, canBuild,
                   "codeman://icons/build.svg"});
    commands_.add({"build.buildProject", "Build Project", "Build", [this] { startBuild(BuildAction::Build, ""); }, canBuild});
    commands_.add({"build.rebuild", "Rebuild", "Build", [this] { startBuild(BuildAction::Rebuild); }, canBuild});
    commands_.add({"build.clean", "Clean", "Build", [this] { startBuild(BuildAction::Clean, ""); }, canBuild});
    commands_.add({"build.stop", "Stop Build", "Build", [this] { builds_->stop(); }, [this] { return builds_->busy(); }});
    commands_.add({"build.chooseTarget", "Select Build Target…", "Build",
                   [this] { openBuildTargetMenu(document_->GetElementById("build-target")); },
                   [this] { return hasProject() && cmake_->active() && !cmake_->model().targets.empty(); }});
    commands_.add({"view.toggleBuild", "Build", "View", [this] { tools_->activate("build"); }, canBuild,
                   "codeman://icons/build.svg"});
    commands_.add({"run.run", "Run", "Run", [this] { startRun(); },
                   [this] {
                       return hasProject() &&
                              (javaRunMode() || (runs_->selected() && (cmake_->active() || runs_->selected()->java())));
                   },
                   "codeman://icons/run.svg"});
    commands_.add({"run.stop", "Stop", "Run",
                   [this] {
                       if (debugs_->busy())
                           debugs_->stop();
                       else if (runs_->busy())
                           runs_->stop();
                       else if (tests_->busy())
                           tests_->stop();
                       else
                           builds_->stop();
                   },
                   [this] { return debugs_->busy() || runs_->busy() || tests_->busy() || builds_->busy(); },
                   "codeman://icons/stop.svg"});
    commands_.add({"debug.debug", "Debug", "Run", [this] { startDebug(); },
                   [this] {
                       if (javaRunMode())
                           return !javaRunChoice().task;
                       return hasProject() && runs_->selected() && (cmake_->active() || runs_->selected()->java());
                   },
                   "codeman://icons/debug.svg"});
    auto paused = [this] { return debugs_->paused(); };
    commands_.add({"debug.resume", "Resume Program", "Run", [this] { debugs_->resume(); }, paused, "codeman://icons/resume.svg"});
    commands_.add({"debug.pause", "Pause Program", "Run", [this] { debugs_->pause(); },
                   [this] { return debugs_->state() == Debugs::State::Running; }, "codeman://icons/pause.svg"});
    commands_.add({"debug.stepOver", "Step Over", "Run", [this] { debugs_->stepOver(); }, paused, "codeman://icons/step-over.svg"});
    commands_.add({"debug.stepInto", "Step Into", "Run", [this] { debugs_->stepInto(); }, paused, "codeman://icons/step-into.svg"});
    commands_.add({"debug.stepOut", "Step Out", "Run", [this] { debugs_->stepOut(); }, paused, "codeman://icons/step-out.svg"});
    auto pausedInEditor = [this] { return debugs_->paused() && editors_->active(); };
    commands_.add({"debug.runToCursor", "Run to Cursor", "Run",
                   [this] {
                       if (EditorTab* tab = editors_->active()) {
                           saveQuietly();
                           debugs_->runToCursor(tab->path, int(tab->editor->caretLine()));
                       }
                   },
                   pausedInEditor});
    commands_.add({"debug.setNextStatement", "Set Next Statement", "Run",
                   [this] {
                       EditorTab* tab = editors_->active();
                       std::string why;
                       if (tab && !debugs_->setNextStatement(tab->path, int(tab->editor->caretLine()), why))
                           message(why);
                   },
                   pausedInEditor});
    commands_.add({"debug.attach", "Attach to Process\u2026", "Run", [this] { attachToProcess(); },
                   [this] { return hasProject(); }});
    commands_.add({"debug.downloadDebugger", "Download Debugger", "Run",
                   [this] {
                       message("Downloading " + debugs_->downloadable() + "…");
                       debugs_->download();
                   },
                   [this] { return !debugs_->downloadable().empty() && !debugs_->downloading(); }});
    commands_.add({"debug.cancelDownload", "Cancel Debugger Download", "Run", [this] { debugs_->cancelDownload(); },
                   [this] { return debugs_->downloading(); }});
    commands_.add({"debug.evaluate", "Evaluate Expression\u2026", "Run", [this] { evaluateExpression(); }, paused});
    commands_.add({"debug.addWatch", "Add to Watches", "Run",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           addWatch(expressionAtCaret(*tab));
                   },
                   [this] {
                       const EditorTab* tab = editors_->active();
                       return tab && !expressionAtCaret(*tab).empty();
                   }});
    commands_.add({"debug.toggleBreakpoint", "Toggle Line Breakpoint", "Run",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           toggleBreakpoint(tab->path, tab->editor->caretLine());
                   },
                   haveEditor});
    commands_.add({"debug.editBreakpoint", "Edit Breakpoint\u2026", "Run",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           editBreakpoint(tab->path, tab->editor->caretLine());
                   },
                   haveEditor});
    commands_.add({"debug.toggleBreakpointEnabled", "Enable or Disable Breakpoint", "Run",
                   [this] {
                       if (EditorTab* tab = editors_->active())
                           if (const LineBreakpoint* b = breakpoints_.find(tab->path, int(tab->editor->caretLine())))
                               enableBreakpoint(DebugView::lineKey(b->file, b->line), !b->enabled);
                   },
                   [this] {
                       const EditorTab* tab = editors_->active();
                       return tab && breakpoints_.find(tab->path, int(tab->editor->caretLine()));
                   }});
    commands_.add({"debug.addFunctionBreakpoint", "Add Function Breakpoint\u2026", "Run", [this] { editFunctionBreakpoint({}); },
                   [this] { return hasProject(); }});
    commands_.add({"debug.viewBreakpoints", "View Breakpoints", "Run",
                   [this] {
                       debugView_->showPane(DebugView::Pane::Breakpoints);
                       showDebug();
                       tools_->activate("debug");
                   },
                   [this] { return hasProject(); }});
    commands_.add({"debug.removeAllBreakpoints", "Remove All Breakpoints", "Run", [this] { removeAllBreakpoints(); },
                   [this] { return breakpoints_.any(); }});
    commands_.add({"view.toggleDebug", "Debug", "View", [this] { tools_->activate("debug"); }, canBuild,
                   "codeman://icons/debug.svg"});
    commands_.add({"test.runAll", "Run All Tests", "Run", [this] { startTests({}); }, canBuild, "codeman://icons/test.svg"});
    commands_.add({"test.rerunFailed", "Rerun Failed Tests", "Run",
                   [this] {
                       saveQuietly();
                       if (!cmake_->active() && javaBuild_.kind != JavaBuildKind::None)
                           runJavaTests(tests_->failed());
                       else if (tests_->rerunFailed())
                           tools_->show("tests", false);
                   },
                   [this] { return hasProject() && tests_->count(TestStatus::Failed) > 0; }});
    commands_.add({"test.refresh", "Refresh Tests", "Run", [this] { tests_->discover(); }, canBuild});
    commands_.add({"view.toggleTests", "Tests", "View", [this] { tools_->activate("tests"); }, canBuild,
                   "codeman://icons/test.svg"});
    commands_.add({"run.editConfigurations", "Edit Configurations…", "Run", [this] { editRunConfigurations(); },
                   [this] { return hasProject() && cmake_->active() && !runs_->configurations().empty(); }});
    commands_.add({"view.toggleRun", "Run", "View", [this] { tools_->activate("run"); }, canBuild,
                   "codeman://icons/run.svg"});
    commands_.add({"view.toggleCommit", "Commit", "View", [this] { tools_->activate("commit"); }, haveProject,
                   "codeman://icons/git-commit.svg"});
    commands_.add({"vcs.commit", "Commit…", "Git",
                   [this] {
                       tools_->show("commit", false);
                       commitView_->focus();
                   },
                   [this] { return vcs_->active(); }, "codeman://icons/git-commit.svg"});
    commands_.add({"vcs.showDiff", "Show Diff", "Git", [this] { showFileDiff(); },
                   [this] { return vcs_->active() && editors_->active(); }});
    commands_.add({"vcs.refresh", "Refresh Git Status", "Git",
                   [this] {
                       vcs_->refresh();
                       logStale_ = true;
                   },
                   [this] { return vcs_->active(); }, "refresh-cw"});
    commands_.add({"view.toggleGit", "Git", "View", [this] { tools_->activate("git"); }, haveProject,
                   "codeman://icons/git-branch.svg"});
    const auto gitOn = [this] { return vcs_->active(); };
    const auto canSync = [this] { return vcs_->active() && vcs_->networking().empty() && !vcs_->status().head.empty(); };
    commands_.add({"vcs.branches", "Branches…", "Git", [this] { showBranches(); }, gitOn, "codeman://icons/git-branch.svg"});
    commands_.add({"vcs.newBranch", "New Branch…", "Git", [this] { newBranchDialog(); },
                   [this] { return vcs_->active() && !vcs_->status().head.empty(); }, "plus"});
    commands_.add({"vcs.fetch", "Fetch", "Git", [this] { syncRepository(GitOperation::Fetch); }, canSync, "refresh-cw"});
    commands_.add({"vcs.pull", "Pull", "Git", [this] { syncRepository(GitOperation::Pull); }, canSync, "download"});
    commands_.add({"vcs.push", "Push", "Git", [this] { syncRepository(GitOperation::Push); }, canSync, "upload"});
    commands_.add({"vcs.cancelNetwork", "Stop Fetch, Pull or Push", "Git", [this] { vcs_->cancelNetwork(); },
                   [this] { return !vcs_->networking().empty(); }, "x"});
    commands_.add({"vcs.annotate", "Annotate with Git Blame", "Git", [this] { toggleBlame(); },
                   [this] { return vcs_->active() && editors_->active() && !vcs_->status().head.empty(); }});
    commands_.add({"view.toggleTerminal", "Terminal", "View", [this] { tools_->activate("terminal"); }, {},
                   "codeman://icons/terminal.svg"});
    commands_.add({"terminal.newTab", "New Terminal Tab", "View", [this] {
                       tools_->show("terminal", false);
                       terminalView_->newTab(root_);
                   }, {}, "codeman://icons/terminal.svg"});
    commands_.add({"view.toggleCMake", "CMake", "View", [this] { tools_->activate("cmake"); },
                   [this] { return hasProject() && cmake_->active(); }, "codeman://icons/file-cmake.svg"});
    commands_.add({"view.toggleHierarchy", "Hierarchy", "View", [this] { tools_->activate("hierarchy"); }, haveProject,
                   "codeman://icons/hierarchy.svg"});
    commands_.add({"navigate.switchHeaderSource", "Switch Header/Source", "Navigate",
                   [this] { refactoring_->switchHeaderSource(); }, haveEditor});
    commands_.add({"code.completion", "Basic Completion", "Code", [this] { completion_->complete(); }, writable});
    commands_.add({"code.parameterInfo", "Parameter Info", "Code", [this] { completion_->parameterInfo(); }, haveEditor});
    commands_.add({"help.quickDocumentation", "Quick Documentation", "Help", [this] { insight_->hoverAtCaret(); }, haveEditor});
    commands_.add({"navigate.back", "Back", "Navigate", [this] { navigate(true); },
                   [this] { return !navigationBack_.empty(); }});
    commands_.add({"navigate.forward", "Forward", "Navigate", [this] { navigate(false); },
                   [this] { return !navigationForward_.empty(); }});
    commands_.add({"lsp.restart", "Restart Language Server", "Code",
                   [this] {
                       for (const LanguageServers::Status& s : servers_->statuses())
                           servers_->restart(s.id);
                   },
                   [this] { return !servers_->statuses().empty(); }});
    // The active file's server, when it's missing and its pack has a build to download
    auto downloadableServer = [this]() -> std::string {
        EditorTab* tab = editors_->active();
        const std::string id = tab ? servers_->serverIdFor(*tab) : std::string();
        for (const LanguageServers::Status& s : servers_->statuses())
            if (s.id == id && s.state == LanguageServers::State::Missing && !servers_->downloadable(id).empty())
                return id;
        return {};
    };
    commands_.add({"lsp.downloadServer", "Download Language Server", "Code",
                   [this, downloadableServer] {
                       if (const std::string id = downloadableServer(); !id.empty())
                           servers_->download(id);
                   },
                   [downloadableServer] { return !downloadableServer().empty(); }});
    commands_.add({"view.toggleProblems", "Problems", "View", [this] { tools_->activate("problems"); }, haveProject,
                   "codeman://icons/problems.svg"});

    // Folding
    commands_.add({"editor.collapse", "Collapse", "Code",
                   [editor] { editor()->collapseAt(editor()->caretLine()); }, haveEditor});
    commands_.add({"editor.expand", "Expand", "Code", [editor] { editor()->expandAt(editor()->caretLine()); }, haveEditor});
    commands_.add({"editor.collapseAll", "Collapse All", "Code", [editor] { editor()->collapseAll(); }, haveEditor});
    commands_.add({"editor.expandAll", "Expand All", "Code", [editor] { editor()->expandAll(); }, haveEditor});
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

    // Tool windows: their shortcuts show, focus and hide them as in IntelliJ
    commands_.add({"view.toggleProject", "Project", "View", [this] { tools_->activate("project"); }, haveProject, "folder"});
    commands_.add({"view.toggleNotifications", "Notifications", "View", [this] { tools_->activate("notifications"); },
                   haveProject, "bell"});
    commands_.add({"view.toggleStructure", "Structure", "View",
                   [this] {
                       tools_->activate("structure");
                       if (tools_->visible("structure"))
                           structure_->show(editors_->active(), true);
                   },
                   haveProject, "codeman://icons/structure.svg"});
    commands_.add({"view.hideToolWindows", "Hide All Tool Windows", "View",
                   [this] {
                       tools_->hideAll();
                       editors_->focusActive();
                   },
                   haveProject});
    commands_.add({"view.restoreToolButtons", "Restore Tool Window Buttons", "View", [this] { tools_->restoreButtons(); },
                   [this] {
                       for (const std::string& id : tools_->ids())
                           if (!tools_->onBar(id))
                               return true;
                       return false;
                   }});
    commands_.add({"view.compact", "Compact Layout", "View",
                   [this] { settings_.set("workbench.compact", !settings_.get("workbench.compact", false)); }});
    commands_.add({"view.mainMenuBar", "Main Menu as a Menu Bar", "View", [this] {
                       const bool bar = !document_->GetElementById("menus")->IsClassSet("cm-hidden");
                       settings_.set("workbench.mainMenu", std::string(bar ? "button" : "menuBar"));
                   }});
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
    commands_.add({"view.toggleFind", "Find", "View", [this] { tools_->activate("find"); }, haveProject, "search"});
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
    commands_.add({"java.chooseJdk", "Project JDK…", "Java", [this] { chooseJdk(); }, haveProject});
    commands_.add({"view.toggleJavaBuild", "Gradle or Maven", "View", [this] { tools_->activate("javabuild"); }, haveProject,
                   "codeman://icons/build-tool.svg"});
    commands_.add({"javabuild.reload", "Reload Gradle or Maven Project", "Build", [this] { reloadJavaBuild(); },
                   [this] { return javaBuild_.kind != JavaBuildKind::None; }, "refresh-cw"});
    commands_.add({"project.trust", "Trust Project", "File", [this] { trustProject(); },
                   [this] { return hasProject() && !projectTrusted_; }, "codeman://icons/shield.svg"});
    commands_.add({"navigate.gotoClass", "Go to Class…", "Navigate", [this] { gotoSymbol(true); }, haveProject});
    commands_.add({"navigate.gotoSymbol", "Go to Symbol…", "Navigate", [this] { gotoSymbol(false); }, haveProject});
    commands_.add({"navigate.recentLocations", "Recent Locations…", "Navigate",
                   [this] {
                       // Again while it's open: the other list, as in IntelliJ
                       const bool open = quick_.isOpen() && quick_.title().rfind("Recent ", 0) == 0 &&
                                         quick_.title().find("Locations") != std::string::npos;
                       const bool changed = open && quick_.title() == "Recent Locations";
                       recentLocations(changed);
                   },
                   haveProject, "clock"});
    commands_.add({"navigate.gotoLine", "Go to Line:Column…", "Navigate", [this] { gotoLine(); }, haveEditor});
    commands_.add({"editor.nextTab", "Next Tab", "Navigate", [this] { editors_->cycle(1); }, haveEditor});
    commands_.add({"editor.previousTab", "Previous Tab", "Navigate", [this] { editors_->cycle(-1); }, haveEditor});
    commands_.add({"project.reveal", "Select in Project", "Navigate", [this] { revealActive(); },
                   [this] { return hasProject() && editors_->active(); }});

    commands_.add({"help.about", "About CodeMan", "Help", [this] { showAbout(); }, {}, "info"});
    commands_.add({"help.checkForUpdates", "Check for Updates…", "Help", [this] { checkForUpdates(true); },
                   [this] { return !checkingForUpdates(); }});
    commands_.add({"extensions.permissions", "Extension Permissions\u2026", "Extensions",
                   [this] { showExtensionPermissions(); }, {}, "lock"});
    commands_.add({"extensions.install", "Install Extension\u2026", "Extensions", [this] { showInstallChoices(nullptr); },
                   {}, "plus"});
    commands_.add({"extensions.manage", "Manage Extensions", "Extensions",
                   [this] {
                       setExtensionsView("Installed");
                       tools_->show("extensions");
                   },
                   {}, "codeman://icons/extensions.svg"});
    commands_.add({"extensions.restart", "Restart Extensions", "Extensions",
                   [this] {
                       for (const PackInfo& pack : packRegistry().packs())
                           if (!pack.main.empty())
                               startCodeExtension(pack.id);
                   },
                   {}, "refresh-cw"});
    // One for each tool window that later phases or extensions add without a command of their own
    for (const std::string& id : tools_->ids()) {
        const ToolWindowSpec* spec = tools_->spec(id);
        if (!spec->command.empty() && commands_.find(spec->command))
            continue;
        commands_.add({"view.tool." + id, spec->title, "View", [this, id] { tools_->activate(id); }, haveProject, spec->icon});
    }
}

std::vector<tmui::MenuItem> Workbench::menuItems(const std::string& menu, Rml::Element* anchor)
{
    const auto it = std::find_if(menus.begin(), menus.end(), [&](const auto& m) { return m.first == menu; });
    if (it == menus.end())
        return {};
    std::vector<tmui::MenuItem> items;
    // The menu's own commands, then those extensions put in it
    std::vector<std::string> ids = it->second;
    for (const auto& [where, id] : extensionMenuItems_)
        if (where == menu)
            ids.push_back(id);
    for (const std::string& id : ids) {
        const Command* command = commands_.find(id);
        if (!command)
            continue;
        tmui::MenuItem item;
        item.text = command->title;
        item.icon = command->icon;
        item.enabled = commands_.isEnabled(id);
        item.trailingText = id == "navigate.searchEverywhere" ? "Double Shift" : keymap_.shortcutText(id);
        if (id == "view.toggleProject")
            item.selected = hasProject() && tools_->visible("project");
        if (id == "view.toggleNotifications")
            item.selected = hasProject() && tools_->visible("notifications");
        if (id == "view.toggleStructure")
            item.selected = hasProject() && tools_->visible("structure");
        if (id == "view.toggleProblems")
            item.selected = hasProject() && tools_->visible("problems");
        if (id == "view.toggleHierarchy")
            item.selected = hasProject() && tools_->visible("hierarchy");
        if (id == "view.compact")
            item.selected = settings_.get("workbench.compact", false);
        if (id == "view.mainMenuBar")
            item.selected = !document_->GetElementById("menus")->IsClassSet("cm-hidden");
        if (id == "view.toggleDark")
            item.selected = settings_.get("theme.dark", true);
        if (id == "view.toggleFind")
            item.selected = tools_->visible("find");
        if (id == "view.softWrap")
            item.selected = editors_->active() && editors_->active()->editor->softWrap();
        if (id == "file.toggleReadOnly")
            item.selected = editors_->active() && editors_->active()->editor->readOnly();
        if (id == "file.lineEndingLF" || id == "file.lineEndingCRLF")
            item.selected = editors_->active() && editors_->active()->crlf == (id == "file.lineEndingCRLF");
        if (id == "file.openRecent")
        {
            // Opens beside the item on hover; a click (or Enter) opens it under the menu's title instead
            item.onClick = [this, anchor] { openRecentMenu(anchor); };
            item.trailingText = "›";
            item.enabled = item.enabled && !recent_.all().empty();
        }
        else
            item.onClick = [this, id] { commands_.run(id); };
        items.push_back(std::move(item));
    }
    return items;
}

void Workbench::openMenu(const std::string& menu, Rml::Element* anchor)
{
    std::vector<tmui::MenuItem> items = menuItems(menu, anchor);
    if (items.empty())
        return;
    // Which item is Open Recent, for its submenu
    int recentIndex = -1;
    {
        const auto it = std::find_if(menus.begin(), menus.end(), [&](const auto& m) { return m.first == menu; });
        const auto at = std::find(it->second.begin(), it->second.end(), std::string("file.openRecent"));
        if (at != it->second.end()) {
            int index = 0;
            for (auto i = it->second.begin(); i != at; ++i)
                index += commands_.find(*i) ? 1 : 0;
            recentIndex = index;
        }
    }
    anchor->SetClass("cm-open", true);
    const Rml::ObserverPtr<Rml::Element> weakAnchor = anchor->GetObserverPtr();
    tmui::Overlay overlay = tmui::openMenu(anchor, std::move(items),
                                           {.offsetY = 2.f, .minWidth = 260.f, .onClose = [weakAnchor] {
                                                if (weakAnchor)
                                                    weakAnchor->SetClass("cm-open", false);
                                            }});
    if (!overlay.isOpen())
        return;
    if (recentIndex >= 0)
        addSubmenu(overlay, recentIndex, [this] { return recentItems(); });
    followMenuBar(overlay, anchor);
}

std::vector<tmui::MenuItem> Workbench::recentItems()
{
    std::vector<tmui::MenuItem> items;
    for (const RecentProject& project : recent_.all())
        items.push_back({.text = project.name, .onClick = [this, path = project.path] { openProject(path); },
                         .icon = "folder", .trailingText = project.path, .selected = fs::path(project.path) == root_});
    return items;
}

void Workbench::openRecentMenu(Rml::Element* anchor)
{
    std::vector<tmui::MenuItem> items = recentItems();
    if (items.empty())
        return;
    tmui::openMenu(anchor, std::move(items), {.offsetY = 2.f, .minWidth = 320.f});
}

void Workbench::followMenuBar(tmui::Overlay overlay, Rml::Element* anchor)
{
    // While a menu from the bar is open, moving the pointer onto another title opens that menu instead, as in
    // most applications. The open menu is modal, so its own document sees the pointer, not the bar
    Rml::Element* menuBar = document_->GetElementById("menus");
    if (!menuBar || anchor->GetParentNode() != menuBar)
        return;
    listen(overlay.document(), Rml::EventId::Mousemove, [this, overlay, anchor, menuBar](Rml::Event& event) mutable {
        const float x = event.GetParameter<float>("mouse_x", 0.f), y = event.GetParameter<float>("mouse_y", 0.f);
        for (int i = 0; i < menuBar->GetNumChildren(); ++i) {
            Rml::Element* title = menuBar->GetChild(i);
            const Rml::Variant* menu = title->GetAttribute("data-menu");
            if (!menu || title == anchor)
                continue;
            const Rml::Vector2f at = title->GetAbsoluteOffset(Rml::BoxArea::Border);
            const Rml::Vector2f size = title->GetBox().GetSize(Rml::BoxArea::Border);
            if (x < at.x || y < at.y || x >= at.x + size.x || y >= at.y + size.y)
                continue;
            // After this event: closing the menu takes its document, and this listener, with it
            app_.post([this, overlay, title, name = menu->Get<Rml::String>(), alive = std::weak_ptr<char>(alive_)]() mutable {
                if (alive.expired() || !overlay.isOpen())
                    return;
                tmui::closeOverlays(document_->GetContext());
                openMenu(name, title);
            });
            return;
        }
    });
}

namespace {

bool menuContains(Rml::Element* e, Rml::Vector2f at)
{
    const Rml::Vector2f o = e->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f s = e->GetBox().GetSize(Rml::BoxArea::Border);
    return at.x >= o.x && at.y >= o.y && at.x < o.x + s.x && at.y < o.y + s.y;
}

/** The pointer moved from [from] to [to] inside the triangle between [from] and [panel]'s near edge */
bool headingTowards(Rml::Vector2f from, Rml::Vector2f to, Rml::Element* panel)
{
    const Rml::Vector2f o = panel->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f s = panel->GetBox().GetSize(Rml::BoxArea::Border);
    const float edge = o.x >= from.x ? o.x : o.x + s.x;
    if ((edge - from.x) * (to.x - from.x) <= 0.f)
        return false; // not moving sideways towards it
    const Rml::Vector2f a{edge, o.y}, b{edge, o.y + s.y};
    auto side = [](Rml::Vector2f p, Rml::Vector2f q, Rml::Vector2f r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
    const float d1 = side(from, a, to), d2 = side(a, b, to), d3 = side(b, from, to);
    const bool negative = d1 < 0 || d2 < 0 || d3 < 0, positive = d1 > 0 || d2 > 0 || d3 > 0;
    return !(negative && positive);
}

} // namespace

void Workbench::addSubmenu(tmui::Overlay parent, int index, std::function<std::vector<tmui::MenuItem>()> items)
{
    Rml::Element* item = parent.document()->GetElementById("tm-menu-item-" + std::to_string(index));
    if (!item || item->IsClassSet("tm-disabled"))
        return;
    // Opens beside the item when the pointer moves onto it. On a move, not on hover: a menu that opens under a
    // still pointer (the ☰ button's, at the window's corner) would open its first item's submenu at once. The
    // submenu is an overlay of its own on top, so the parent sees no pointer while it's open: leaving the submenu
    // for another of the parent's items closes it
    listen(item, Rml::EventId::Mousemove, [this, parent, item, items](Rml::Event&) mutable {
        if (item->IsClassSet("cm-open") || !parent.isOpen())
            return;
        std::vector<tmui::MenuItem> list = items();
        if (list.empty())
            return;
        for (tmui::MenuItem& entry : list)
            entry.onClick = [parent, run = std::move(entry.onClick)]() mutable {
                parent.close();
                if (run)
                    run();
            };
        const float dp = document_->GetContext()->GetDensityIndependentPixelRatio();
        const Rml::Vector2f size = item->GetBox().GetSize(Rml::BoxArea::Border);
        item->SetClass("cm-open", true);
        const Rml::ObserverPtr<Rml::Element> weakItem = item->GetObserverPtr();
        tmui::Overlay sub = tmui::openMenu(item, std::move(list),
                                           {.offsetX = size.x / dp + 6.f, .offsetY = -size.y / dp - 6.f,
                                            .minWidth = 260.f, .onClose = [weakItem] {
                                                if (weakItem)
                                                    weakItem->SetClass("cm-open", false);
                                            }});
        if (!sub.isOpen())
            return;
        // The submenu is modal, so its document sees the pointer everywhere. It closes when the pointer moves onto
        // another of the parent's items, unless it's on its way to the submenu: crossing the parent's padding, the
        // gap, or a corner of the next item on a slant towards it keeps it open
        Rml::Element* parentPanel = parent.panel();
        // A press outside both menus closes both, as one click. The kit closes the submenu and keeps the press from
        // everything under it, the parent included; this listener on the same document still hears it
        listen(sub.document(), Rml::EventId::Mousedown, [this, parent, sub, parentPanel](Rml::Event& event) mutable {
            const Rml::Vector2f at{event.GetParameter<float>("mouse_x", 0.f), event.GetParameter<float>("mouse_y", 0.f)};
            Rml::Element* panel = sub.panel();
            if ((panel && menuContains(panel, at)) || (parentPanel && menuContains(parentPanel, at)))
                return;
            app_.post([parent, alive = std::weak_ptr<char>(alive_)]() mutable {
                if (!alive.expired())
                    parent.close();
            });
        }, true);
        auto last = std::make_shared<Rml::Vector2f>(-1.f, -1.f);
        listen(sub.document(), Rml::EventId::Mousemove, [this, sub, item, parentPanel, last](Rml::Event& event) mutable {
            const Rml::Vector2f at{event.GetParameter<float>("mouse_x", 0.f), event.GetParameter<float>("mouse_y", 0.f)};
            const Rml::Vector2f from = *last;
            *last = at;
            Rml::Element* panel = sub.panel();
            if (!panel || !parentPanel)
                return;
            Rml::Element* over = nullptr;
            Rml::ElementList items;
            parentPanel->QuerySelectorAll(items, ".tm-menu-item");
            for (Rml::Element* e : items)
                if (menuContains(e, at))
                    over = e;
            if (!over || over == item || menuContains(panel, at))
                return;
            if (from.x >= 0.f && headingTowards(from, at, panel))
                return;
            app_.post([sub, alive = std::weak_ptr<char>(alive_)]() mutable {
                if (!alive.expired())
                    sub.close();
            });
        });
    });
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

// --- Version control ---

std::string Workbench::vcsClass(const fs::path& path) const
{
    const GitChange change = vcs_->changeOf(path);
    return change == GitChange::None ? std::string() : std::string("cm-vcs-") + gitChangeName(change);
}

void Workbench::renderCommitView()
{
    std::string note;
    if (!hasProject())
        note = "Open a project to see its changes.";
    else if (vcs_->repository().empty())
        note = "This project isn't in a git repository.";
    else if (vcs_->git().empty())
        note = "git wasn't found. Install it, or set git.path in your settings.";
    else if (!vcs_->blocked().empty())
        note = "Git is off for this project: " + vcs_->blocked() + ".";
    commitView_->show(vcs_->status(), vcs_->repository(), note);
}

void Workbench::commitChanges(const std::string& text, bool amend)
{
    if (!vcs_->active())
        return;
    saveQuietly(); // so a file changed again after staging shows as changed in the window afterwards
    withRepositoryCommands(GitOperation::Commit, "Commit",
                           [this, text, amend](bool repositoryCommands) { runCommit(text, amend, repositoryCommands); });
}

void Workbench::withRepositoryCommands(GitOperation operation, const std::string& what, std::function<void(bool)> go)
{
    const RepositoryCommands found = operationCommands(vcs_->git(), vcs_->repository(), operation);
    // The answer holds for exactly what was shown: changed hooks or settings are asked about again
    if (found.names.empty() ||
        std::find(gitAllowedCommands_.begin(), gitAllowedCommands_.end(), found.fingerprint) != gitAllowedCommands_.end()) {
        go(true);
        return;
    }
    std::string commands;
    for (const std::string& c : found.names)
        commands += (commands.empty() ? "" : ", ") + c;
    std::string verb = gitOperationName(operation);
    for (char& c : verb)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    // The repository's own hooks, signing program or credential helper: a folder from someone else can carry them
    auto dialog = std::make_shared<tmui::Dialog>(tmui::Dialog::open(
        app_.context(),
        {.title = "Run this repository's " + verb + " commands?",
         .description = what + " runs commands that come with this repository, not with your own git settings: " + commands +
                        ". A folder from someone else can carry them. Run them only if you trust where it came from." +
                        (found.skippable ? "" : " Some of them decide how git connects or merges, so it can't go without them.")}));
    dialog->addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog] { dialog->close(); });
    if (found.skippable)
        dialog->addAction(what + " Without Them", {.variant = tmui::Variant::Secondary}, [dialog, go] {
            dialog->close();
            go(false);
        });
    dialog->addAction("Run Them", {}, [this, dialog, go, fingerprint = found.fingerprint] {
        dialog->close();
        gitAllowedCommands_.push_back(fingerprint);
        if (gitAllowedCommands_.size() > 16)
            gitAllowedCommands_.erase(gitAllowedCommands_.begin());
        saveSessionNow();
        go(true);
    });
}

void Workbench::runCommit(const std::string& text, bool amend, bool repositoryCommands)
{
    commitView_->setBusy(true);
    vcs_->commit(text, amend, repositoryCommands, [this, text, amend](const GitResult& r) {
        if (r.exitCode == 0) {
            const std::string first = text.substr(0, text.find('\n'));
            status(std::string(amend ? "Amended: " : "Committed: ") + first);
            commitView_->setMessage({});
            commitView_->setAmend(false);
            return;
        }
        // A hook said no, or git wants an identity: its words
        std::string why = r.out;
        while (!why.empty() && (why.back() == '\n' || why.back() == ' '))
            why.pop_back();
        message("Commit failed: " + (why.empty() ? "git exited with " + std::to_string(r.exitCode) : why));
    });
}

void Workbench::showChangeDiff(const fs::path& path, CommitView::Group group)
{
    if (!vcs_->active())
        return;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    const GitStatus status = vcs_->status();
    const auto entry = status.files.find(path);
    const fs::path from = entry != status.files.end() && !entry->second.from.empty() ? entry->second.from : path;
    const bool stagedToo = entry != status.files.end() && entry->second.staged != '.' && entry->second.staged != '?';
    const std::string title = path.lexically_relative(root).generic_string();
    vcs_->background([this, git, root, path, from, group, stagedToo, title]() -> std::function<void()> {
        DiffSide left, right;
        // The file as git sees it: a symlink is its target's name, and anything but a file is nothing
        auto disk = [&]() -> std::string {
            std::error_code ec;
            const fs::file_status st = fs::symlink_status(path, ec);
            if (fs::is_symlink(st))
                return fs::read_symlink(path, ec).generic_string();
            if (!fs::is_regular_file(st))
                return {};
            constexpr std::uintmax_t limit = 16u << 20;
            if (fs::file_size(path, ec) > limit)
                return "(The file is over 16 MB: not shown)\n";
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        if (group == CommitView::Group::Staged) {
            left = {"HEAD", headText(git, root, from).value_or("")};
            right = {"Staged", indexText(git, root, path).value_or("")};
        } else if (group == CommitView::Group::Changes) {
            left = {stagedToo ? "Staged" : "HEAD", indexText(git, root, path).value_or("")};
            right = {"Working tree", disk()};
        } else {
            left = {"Not in git", ""};
            right = {"Working tree", disk()};
        }
        return [this, path, title, left = std::move(left), right = std::move(right)]() mutable {
            diffView_->show(path, title, std::move(left), std::move(right));
        };
    });
}

void Workbench::showFileDiff()
{
    EditorTab* tab = editors_->active();
    if (!tab || !vcs_->active())
        return;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    const fs::path path = tab->path;
    std::string text = tab->editor->buffer().text();
    vcs_->background([this, git, root, path, text = std::move(text)]() mutable -> std::function<void()> {
        DiffSide left{"HEAD", headText(git, root, path).value_or("")};
        DiffSide right{"Your version", std::move(text)};
        const std::string title = path.lexically_relative(root).generic_string();
        return [this, path, title, left = std::move(left), right = std::move(right)]() mutable {
            diffView_->show(path, title, std::move(left), std::move(right));
        };
    });
}

namespace {

/** The end of git's output, for a message: its last few lines */
std::string gitWords(const GitResult& r)
{
    std::string out = r.out;
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ' || out.back() == '\r'))
        out.pop_back();
    if (out.empty())
        return r.missing ? "git couldn't be started" : "git exited with " + std::to_string(r.exitCode);
    // Progress lines end in \r; keep what's after the last one
    std::string clean;
    for (std::size_t pos = 0; pos <= out.size();) {
        std::size_t end = out.find('\n', pos);
        if (end == std::string::npos)
            end = out.size();
        std::string line = out.substr(pos, end - pos);
        if (const std::size_t cr = line.rfind('\r'); cr != std::string::npos)
            line = line.substr(cr + 1);
        if (!line.empty())
            clean += (clean.empty() ? "" : "\n") + line;
        pos = end + 1;
    }
    std::vector<std::string> lines;
    for (std::size_t pos = 0; pos <= clean.size();) {
        std::size_t end = clean.find('\n', pos);
        if (end == std::string::npos)
            end = clean.size();
        lines.push_back(clean.substr(pos, end - pos));
        pos = end + 1;
    }
    std::string text;
    for (std::size_t i = lines.size() > 4 ? lines.size() - 4 : 0; i < lines.size(); ++i)
        text += (text.empty() ? "" : "\n") + lines[i];
    return text;
}

/** "2026-03-04  Ann": a blamed line's column */
std::string blameText(const GitBlameLine& line)
{
    if (line.hash.empty())
        return {};
    const std::time_t t = std::time_t(line.time);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char date[16];
    std::strftime(date, sizeof date, "%Y-%m-%d", &tm);
    std::string author = line.author;
    // Up to 14 characters of it, cut on a character's start
    std::size_t chars = 0, cut = author.size();
    for (std::size_t i = 0; i < author.size(); ++i)
        if ((static_cast<unsigned char>(author[i]) & 0xC0) != 0x80 && chars++ == 14) {
            cut = i;
            break;
        }
    if (cut < author.size())
        author = author.substr(0, cut) + "…";
    return std::string(date) + "  " + author;
}

} // namespace

void Workbench::loadLog()
{
    logStale_ = false;
    if (!vcs_->active()) {
        std::string note = "This project isn't in a git repository.";
        if (!hasProject())
            note = "Open a project to see its history.";
        else if (!vcs_->repository().empty() && vcs_->git().empty())
            note = "git wasn't found. Install it, or set git.path in your settings.";
        else if (!vcs_->blocked().empty())
            note = "Git is off for this project: " + vcs_->blocked() + ".";
        gitLog_->setNote(note);
        return;
    }
    const GitStatus& repo = vcs_->status();
    logHead_ = repo.head + "\n" + repo.branch;
    if (repo.head.empty()) {
        gitLog_->setCommits({}, false);
        return;
    }
    logLoading_ = true;
    constexpr int page = 300;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    vcs_->background([this, git, root]() -> std::function<void()> {
        std::vector<GitCommit> commits = parseLog(runGit(git, root, logArgs(page)).out);
        return [this, commits = std::move(commits)]() mutable {
            logLoading_ = false;
            const bool more = commits.size() == std::size_t(page);
            gitLog_->setCommits(std::move(commits), more);
            if (!logSelect_.empty()) {
                if (!gitLog_->selectHash(logSelect_))
                    status("That commit isn't in the loaded log");
                logSelect_.clear();
            }
        };
    });
}

void Workbench::showCommit(const std::string& hash)
{
    tools_->show("git", false);
    if (gitLog_->selectHash(hash)) {
        gitLog_->focus();
        return;
    }
    // Not loaded (yet): once the log is in
    logSelect_ = hash;
    if (!logLoading_)
        loadLog();
}

void Workbench::showCommitDetails(const GitCommit& commit)
{
    if (!vcs_->active())
        return;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    vcs_->background([this, git, root, commit]() -> std::function<void()> {
        const GitResult message = runGit(git, root, {"show", "-s", "--format=%B", commit.hash, "--"});
        std::vector<GitCommitFile> files = parseCommitFiles(runGit(git, root, commitFilesArgs(commit)).out, root);
        return [this, root, hash = commit.hash, text = message.exitCode == 0 ? message.out : std::string(),
                files = std::move(files)]() mutable { gitLog_->setDetails(hash, text, std::move(files), root); };
    });
}

void Workbench::showCommitFileDiff(const GitCommit& commit, const GitCommitFile& file)
{
    if (!vcs_->active())
        return;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    vcs_->background([this, git, root, commit, file]() -> std::function<void()> {
        const std::string parent = commit.parents.empty() ? std::string() : commit.parents[0];
        const fs::path from = file.from.empty() ? file.path : file.from;
        DiffSide left{parent.empty() ? "Nothing before" : parent.substr(0, 8),
                      parent.empty() || file.letter == 'A' ? std::string() : textAt(git, root, parent, from).value_or("")};
        DiffSide right{commit.hash.substr(0, 8), file.letter == 'D' ? std::string() : textAt(git, root, commit.hash, file.path).value_or("")};
        const std::string title = file.path.lexically_relative(root).generic_string() + " in " + commit.hash.substr(0, 8);
        return [this, path = file.path, title, left = std::move(left), right = std::move(right)]() mutable {
            diffView_->show(path, title, std::move(left), std::move(right));
        };
    });
}

void Workbench::showBranches()
{
    if (!vcs_->active())
        return;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    vcs_->background([this, git, root]() -> std::function<void()> {
        std::vector<GitBranch> branches = parseBranches(runGit(git, root, branchesArgs()).out);
        return [this, branches = std::move(branches)] {
            quick_.open("Git Branches", "Branch name", [this, branches](const std::string& query) {
                std::vector<QuickItem> items;
                auto action = [&](const std::string& text, const std::string& command) {
                    if (!query.empty() && !fuzzyMatch(query, text).matched)
                        return;
                    QuickItem item;
                    item.section = "Actions";
                    item.text = text;
                    item.detail = keymap_.shortcutText(command);
                    item.enabled = commands_.isEnabled(command);
                    item.run = [this, command] { commands_.run(command); };
                    items.push_back(std::move(item));
                };
                action("New Branch…", "vcs.newBranch");
                action("Fetch", "vcs.fetch");
                action("Pull", "vcs.pull");
                action("Push", "vcs.push");
                for (const GitBranch& b : branches) {
                    QuickItem item;
                    item.section = b.remote ? "Remote Branches" : "Local Branches";
                    item.text = b.name;
                    if (!query.empty()) {
                        FuzzyMatch match = fuzzyMatch(query, b.name);
                        if (!match.matched)
                            continue;
                        item.positions = std::move(match.positions);
                    }
                    std::string detail = b.current ? "current" : "";
                    if (!b.upstream.empty())
                        detail += (detail.empty() ? "" : " · ") + b.upstream;
                    if (!b.track.empty())
                        detail += (detail.empty() ? "" : " · ") + b.track;
                    item.detail = detail;
                    // A remote branch that has a local one of its name: that one
                    std::string target = b.name;
                    bool remote = b.remote;
                    if (b.remote) {
                        const std::string local = b.name.substr(b.name.find('/') + 1);
                        for (const GitBranch& l : branches)
                            if (!l.remote && l.name == local) {
                                target = local;
                                remote = false;
                            }
                    }
                    const bool current = b.current;
                    item.run = [this, target, remote, current] {
                        if (current)
                            status("Already on " + target);
                        else
                            checkoutBranch(target, remote);
                    };
                    items.push_back(std::move(item));
                }
                return items;
            });
        };
    });
}

void Workbench::checkoutBranch(const std::string& branch, bool remote)
{
    if (!vcs_->active() || !validBranchName(branch))
        return;
    saveQuietly(); // git switch reads the files on disk
    withRepositoryCommands(GitOperation::Checkout, "Switch", [this, branch, remote](bool repositoryCommands) {
        std::vector<std::string> args = repositoryCommands ? std::vector<std::string>() : withoutCommands();
        for (std::string& a : switchArgs(branch, remote))
            args.push_back(std::move(a));
        vcs_->command(args, std::nullopt, [this, branch, remote](const GitResult& r) {
            if (r.exitCode == 0)
                status("Switched to " + (remote ? branch.substr(branch.find('/') + 1) : branch));
            else
                message("Couldn't switch to " + branch + ": " + gitWords(r));
        });
    });
}

void Workbench::createBranch(const std::string& name)
{
    if (!vcs_->active() || !validBranchName(name))
        return;
    saveQuietly();
    withRepositoryCommands(GitOperation::Checkout, "Switch", [this, name](bool repositoryCommands) {
        std::vector<std::string> args = repositoryCommands ? std::vector<std::string>() : withoutCommands();
        for (std::string& a : newBranchArgs(name))
            args.push_back(std::move(a));
        vcs_->command(args, std::nullopt, [this, name](const GitResult& r) {
            if (r.exitCode == 0)
                status("Made branch " + name);
            else
                message("Couldn't make branch " + name + ": " + gitWords(r));
        });
    });
}

void Workbench::newBranchDialog()
{
    if (!vcs_->active())
        return;
    auto field = std::make_shared<tmui::TextField>();
    const std::string from = vcs_->status().headName();
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "New Branch", .description = from.empty() ? "" : "From " + from + ", and switched to.",
                         .maxWidth = 420.f, .dismissOnOutsideClick = false});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    *field = tmui::TextField(content, {.label = "Name", .placeholder = "feature/name"});
    auto create = [this, field, dialog]() mutable {
        std::string name = field->value();
        name.erase(0, name.find_first_not_of(" \t"));
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t'))
            name.pop_back();
        if (!validBranchName(name)) {
            field->setError(name.empty() ? "A name, please" : "Git can't take that name");
            return;
        }
        dialog.close();
        createBranch(name);
    };
    field->onSubmit([create](const std::string&) mutable { create(); });
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction("Create", {.variant = tmui::Variant::Primary}, create);
    field->focus();
}

void Workbench::syncRepository(GitOperation operation)
{
    if (!vcs_->active() || !vcs_->networking().empty())
        return;
    const GitStatus& s = vcs_->status();
    const std::string branch = s.branch;
    if (operation == GitOperation::Pull)
        saveQuietly(); // pull writes the files
    if (operation == GitOperation::Push && branch.empty()) {
        message("Push needs a branch: HEAD is detached");
        return;
    }
    if (operation == GitOperation::Push && !validBranchName(branch)) {
        message("Push needs a branch name git takes, not " + branch);
        return;
    }
    const bool hasUpstream = !s.upstream.empty();
    const std::string what = gitOperationName(operation);
    auto start = [this, operation, branch, what](const std::string& remote, bool repositoryCommands) {
        std::vector<std::string> args = repositoryCommands ? std::vector<std::string>() : withoutCommands();
        std::vector<std::string> command = operation == GitOperation::Fetch ? fetchArgs()
                                           : operation == GitOperation::Pull ? pullArgs()
                                                                              : pushArgs(branch, remote);
        args.insert(args.end(), command.begin(), command.end());
        const std::string doing = operation == GitOperation::Fetch ? "Fetching" : operation == GitOperation::Pull ? "Pulling" : "Pushing";
        status(doing + "…");
        vcs_->network(args, doing, [this, operation, branch, remote, what](const GitResult& r) {
            logStale_ = true;
            if (r.exitCode != 0) {
                message(what + " failed: " + gitWords(r));
                return;
            }
            if (operation == GitOperation::Push)
                status(remote.empty() ? "Pushed " + branch : "Pushed " + branch + " to " + remote + ", and it tracks it now");
            else if (operation == GitOperation::Pull)
                status(r.out.find("Already up to date") != std::string::npos ? "Already up to date" : "Pulled");
            else
                status("Fetched");
        });
    };
    auto ask = [this, operation, what, start](const std::string& remote) {
        withRepositoryCommands(operation, what, [start, remote](bool repositoryCommands) { start(remote, repositoryCommands); });
    };
    if (operation != GitOperation::Push || hasUpstream) {
        ask({});
        return;
    }
    // No upstream yet: origin, or the only remote
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    vcs_->background([this, git, root, branch, ask]() -> std::function<void()> {
        std::vector<std::string> remotes;
        const GitResult r = runGit(git, root, {"remote"});
        for (std::size_t pos = 0; pos < r.out.size();) {
            std::size_t end = r.out.find('\n', pos);
            if (end == std::string::npos)
                end = r.out.size();
            std::string name = r.out.substr(pos, end - pos);
            if (!name.empty() && name.front() != '-')
                remotes.push_back(name);
            pos = end + 1;
        }
        return [this, remotes, branch, ask] {
            if (remotes.empty()) {
                message("Nothing to push to: this repository has no remote. Add one with git remote add.");
                return;
            }
            const bool origin = std::find(remotes.begin(), remotes.end(), "origin") != remotes.end();
            if (!origin && remotes.size() > 1) {
                message(branch + " has no upstream, and there are several remotes. Push it once with git push -u <remote> " + branch + ".");
                return;
            }
            ask(origin ? "origin" : remotes[0]);
        };
    });
}

void Workbench::toggleBlame()
{
    EditorTab* tab = editors_->active();
    if (!tab || !vcs_->active())
        return;
    if (blames_.erase(tab)) {
        tab->editor->setAnnotations({});
        return;
    }
    if (vcs_->status().changeOf(tab->path) == GitChange::Untracked) {
        message(tab->path.filename().string() + " isn't in git yet: nothing to annotate");
        return;
    }
    runBlame(*tab);
}

void Workbench::runBlame(EditorTab& tab)
{
    Blame& blame = blames_[&tab];
    blame.loading = true;
    blame.head = vcs_->status().head;
    const std::string git = vcs_->git();
    const fs::path root = vcs_->repository();
    const fs::path path = tab.path;
    std::string text = tab.editor->buffer().text();
    const EditorTab* key = &tab;
    vcs_->background([this, git, root, path, key, text = std::move(text)]() mutable -> std::function<void()> {
        const GitResult r = runGit(git, root, blameArgs(root, path), true, text);
        std::vector<GitBlameLine> lines = r.exitCode == 0 ? parseBlame(r.out) : std::vector<GitBlameLine>();
        return [this, key, r, text = std::move(text), lines = std::move(lines)]() mutable {
            const auto it = blames_.find(key);
            if (it == blames_.end())
                return; // turned off, or the tab closed
            if (r.exitCode != 0) {
                blames_.erase(it);
                message("Couldn't annotate: " + gitWords(r));
                return;
            }
            it->second.loading = false;
            it->second.text = std::move(text);
            it->second.lines = std::move(lines);
            it->second.state = std::uint64_t(-1); // shown on the next frame
        };
    });
}

void Workbench::updateBlames()
{
    if (blames_.empty())
        return;
    std::vector<const EditorTab*> live;
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            live.push_back(tab);
    for (auto it = blames_.begin(); it != blames_.end();) {
        if (std::find(live.begin(), live.end(), it->first) == live.end()) {
            it = blames_.erase(it);
            continue;
        }
        EditorTab* tab = const_cast<EditorTab*>(it->first);
        Blame& blame = it->second;
        if (!blame.loading && !vcs_->status().head.empty() && blame.head != vcs_->status().head) {
            // A commit or a checkout: what's blamed on whom changed
            runBlame(*tab);
            ++it;
            continue;
        }
        const std::uint64_t state = tab->editor->model().stateId() ^ (std::uint64_t(tab->editor->buffer().length()) << 32);
        if (blame.loading || blame.state == state) {
            ++it;
            continue;
        }
        blame.state = state;
        // The blamed text's lines follow edits: an unchanged line keeps its commit, an edited one has none
        const std::string text = tab->editor->buffer().text();
        const std::size_t lineCount = tab->editor->buffer().lineCount();
        std::vector<std::string> column(lineCount);
        blame.shown.assign(lineCount, std::string());
        const std::vector<LineChange> changes = diffLines(blame.text, text);
        std::size_t oldLine = 0, newLine = 0;
        auto copyUntil = [&](std::size_t newEnd) {
            for (; newLine < newEnd && newLine < lineCount; ++newLine, ++oldLine)
                if (oldLine < blame.lines.size()) {
                    column[newLine] = blameText(blame.lines[oldLine]);
                    blame.shown[newLine] = blame.lines[oldLine].hash;
                }
        };
        for (const LineChange& c : changes) {
            copyUntil(c.line);
            newLine = c.line + c.count;
            oldLine = c.baseLine + c.baseCount;
        }
        copyUntil(lineCount);
        // Not empty, so the column stays while every line is new
        if (std::all_of(column.begin(), column.end(), [](const std::string& t) { return t.empty(); }) && !column.empty())
            column[0] = " ";
        tab->editor->setAnnotations(std::move(column));
        tab->editor->onAnnotationClick([this, key = it->first](std::size_t line) {
            const auto found = blames_.find(key);
            if (found == blames_.end() || line >= found->second.shown.size() || found->second.shown[line].empty())
                return;
            showCommit(found->second.shown[line]);
        });
        ++it;
    }
}

void Workbench::vcsChanged()
{
    if (!vcs_->active())
        return;
    timers_->restart(vcsTimer_, std::chrono::milliseconds(300), [this] { vcs_->refresh(); });
}

void Workbench::updateLineChanges()
{
    std::map<const EditorTab*, LineChangeKey> keys;
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g)) {
            const LineChangeKey key{tab->editor->model().stateId(), tab->editor->buffer().length(), vcsVersion_};
            const auto old = lineChangeKeys_.find(tab);
            keys[tab] = key;
            if (old != lineChangeKeys_.end() && old->second == key)
                continue;
            const std::optional<std::string> base = vcs_->base(tab->path);
            if (!base) {
                if (!tab->editor->lineChanges().empty())
                    tab->editor->setLineChanges({});
                continue;
            }
            tab->editor->setLineChanges(diffLines(*base, tab->editor->buffer().text()));
        }
    lineChangeKeys_ = std::move(keys);
}

bool Workbench::terminalShortcut(Rml::Event& event)
{
    const KeyChord chord = KeyChord::fromEvent(event);
    const std::string id = keymap_.commandFor(chord);
    if (id.empty() || id == "view.focusEditor")
        return false; // Escape is vim's
#ifndef __APPLE__
    // Ctrl+letter is the shell's (Ctrl+P is its history, Ctrl+R its search), whatever the keymap says
    const bool ctrl = event.GetParameter<int>("ctrl_key", 0) != 0;
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool alt = event.GetParameter<int>("alt_key", 0) != 0;
    const int key = event.GetParameter<int>("key_identifier", 0);
    if (ctrl && !shift && !alt && key >= Rml::Input::KI_A && key <= Rml::Input::KI_Z)
        return false;
#endif
    static const char* const taken[] = {"navigate.searchEverywhere", "navigate.gotoFile", "navigate.gotoClass",
                                        "navigate.gotoSymbol", "app.settings", "app.quit", "terminal.newTab"};
    if (id.rfind("view.", 0) == 0)
        return true;
    for (const char* t : taken)
        if (id == t)
            return true;
    return false;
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
    if (cmake_)
        cmake_->settingsChanged();
    if (servers_)
        servers_->settingsChanged();
    tmui::ThemeSettings theme = app_.theme().settings();
    theme.palette = settings_.get("theme.palette", std::string("bench"));
    theme.dark = settings_.get("theme.dark", true);
    const std::string key = theme.palette + (theme.dark ? "/dark" : "/light");
    if (key != themeKey_) {
        themeKey_ = key;
        app_.theme().setSettings(theme);
        app_.applyTheme();
        editors_->setColors(app_.theme().colors());
        if (terminalView_)
            terminalView_->setColors(app_.theme().terminalColors());
        if (diffView_)
            diffView_->setColors(app_.theme().colors());
    }
    if (terminalView_)
        terminalView_->scrollback = std::size_t(std::clamp(settings_.get("terminal.scrollback", 10000), 100, 1000000));
    applyLayoutSettings();
    if (annotations_)
        annotations_->settingsChanged();
    keymap_ = Keymap::defaults();
    // The user's own only: a project's shortcuts could put Trust Project or Push on keys the user presses anyway
    keymap_.applyOverrides(settings_.userValue("keybindings"));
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
    editor.occurrences = occurrenceStyle();
    editor.display.lineNumbers = settings_.get("editor.lineNumbers", true);
    editor.display.whitespace = settings_.get("editor.showWhitespace", false);
    editor.display.indentGuides = settings_.get("editor.indentGuides", true);
    editor.display.currentLine = settings_.get("editor.highlightCurrentLine", true);
    editor.display.caretBlink = settings_.get("editor.caretBlink", true);
    editor.autoClose = settings_.get("editor.autoCloseBrackets", true);
    editor.trimTrailingWhitespace = settings_.get("files.trimTrailingWhitespace", false);
    editor.finalNewline = settings_.get("files.insertFinalNewline", false);
    {
        // Yours only: a project's settings could name a font file it ships, for the font parser to read
        const std::string family = settings_.getFromUser("editor.font.family", std::string());
        if (family.empty()) {
            editor.fontFamily.clear();
        } else {
            std::string error;
            editor.fontFamily = loadFontFamily(family, error);
            if (!error.empty() && family != fontError_) {
                fontError_ = family; // said once per name, not at every settings change
                message(error);
            }
        }
        editor.fontSize = float(std::clamp(settings_.get("editor.font.size", 0.0), 0.0, 72.0));
        if (editor.fontSize > 0 && editor.fontSize < 6)
            editor.fontSize = 6;
        editor.lineHeight = float(std::clamp(settings_.get("editor.font.lineHeight", 0.0), 0.0, 3.0));
        if (editor.lineHeight > 0 && editor.lineHeight < 1)
            editor.lineHeight = 1;
    }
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

EditorElement::OccurrenceStyle Workbench::occurrenceStyle() const
{
    EditorElement::OccurrenceStyle style;
    style.enabled = settings_.get("editor.occurrences.enabled", true);
    style.alpha = float(std::clamp(settings_.get("editor.occurrences.opacity", 0.16), 0.0, 1.0));
    // A theme color by name, so it suits every palette, or the user's own
    const std::string color = settings_.get("editor.occurrences.color", std::string("grey"));
    const tmui::Colors& colors = app_.theme().colors();
    if (color == "accent")
        style.color = colors.accent.color;
    else if (color == "yellow")
        style.color = colors.warning.color;
    else if (color == "green")
        style.color = colors.success.color;
    else if (color == "red")
        style.color = colors.danger.color;
    else if (auto custom = parseHexColor(color))
        style.color = custom;
    return style; // "grey", or anything unknown: the theme's text color, faint
}

void Workbench::showSettings()
{
    tmui::Dialog dialog = tmui::Dialog::open(app_.context(), {.title = "Settings", .maxWidth = 640.f});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* root = addDiv(content, "cm-settings");
    Rml::Element* sections = addDiv(root, "cm-settings-sections");
    Rml::Element* body = addDiv(root, "cm-settings-body");
    // The section shown: drawn again when another is picked
    auto show = std::make_shared<std::function<void(const std::string&)>>();
    *show = [this, body](const std::string& section) {
        body->SetInnerRML("");
        body->SetScrollTop(0);
        if (section == "keymap")
            renderKeymapSettings(body);
        else
            renderSettingsSection(body, section);
    };
    tmui::Segmented(sections,
                    {{.value = "appearance", .label = "Appearance"}, {.value = "editor", .label = "Editor"},
                     {.value = "files", .label = "Files"}, {.value = "keymap", .label = "Keymap"}},
                    settingsSection_)
        .onSelect([this, show](const std::string& value) {
            settingsSection_ = value;
            (*show)(value);
        });
    (*show)(settingsSection_);

    // A dialog's actions don't close it themselves
    dialog.addAction("Open settings.json", {.variant = tmui::Variant::Ghost}, [this, dialog]() mutable {
        dialog.close();
        openUserSettings();
    });
    dialog.addAction("Done", {.variant = tmui::Variant::Primary}, [dialog]() mutable { dialog.close(); });
}

void Workbench::renderSettingsSection(Rml::Element* list, const std::string& section)
{
    auto row = [&](const char* label) {
        Rml::Element* r = addDiv(list, "cm-setting-row");
        Rml::Element* text = addDiv(r, "tm-body");
        text->SetInnerRML(label);
        return r;
    };
    auto note = [&](const std::string& text) { addDiv(list, "tm-caption tm-muted")->SetInnerRML(escapeRml(text)); };
    auto toggle = [&](const char* label, const std::string& key, bool fallback) {
        tmui::Switch(row(label), settings_.get(key, fallback), label).onChange([this, key](bool on) { settings_.set(key, on); });
    };
    // Number settings shown as a choice; a value set by hand that isn't one of them still shows as picked if it is
    auto numberChoice = [&](const char* label, const std::string& key, double fallback,
                            const std::vector<std::pair<double, std::string>>& choices) {
        std::vector<tmui::Option> options;
        const double current = settings_.get(key, fallback);
        std::string selected;
        for (const auto& [value, text] : choices) {
            char buffer[32];
            std::snprintf(buffer, sizeof buffer, "%g", value);
            options.push_back({.value = buffer, .label = text});
            if (std::abs(value - current) < 1e-6)
                selected = buffer;
        }
        tmui::Segmented(row(label), options, selected).onSelect([this, key](const std::string& value) {
            settings_.set(key, std::stod(value));
        });
    };

    if (section == "appearance") {
        std::vector<tmui::Option> palettes;
        for (const tmui::Palette& palette : tmui::Palettes::all())
            palettes.push_back({.value = palette.id, .label = palette.name});
        tmui::Segmented(row("Colors"), palettes, settings_.get("theme.palette", std::string("bench")))
            .onSelect([this](const std::string& value) { settings_.set("theme.palette", value); });
        tmui::Segmented(row("Mode"), {{.value = "dark", .label = "Dark"}, {.value = "light", .label = "Light"}},
                        settings_.get("theme.dark", true) ? "dark" : "light")
            .onSelect([this](const std::string& value) { settings_.set("theme.dark", value == "dark"); });
        toggle("Compact panels", "workbench.compact", false);
        numberChoice("Size of everything", "workbench.scale", 1.0,
                     {{0.9, "90%"}, {1.0, "100%"}, {1.1, "110%"}, {1.25, "125%"}, {1.5, "150%"}});
        note("The size takes effect the next time CodeMan starts.");
        tmui::Segmented(row("Mark uses of the symbol at the caret"),
                        {{.value = "off", .label = "Off"}, {.value = "grey", .label = "Grey"},
                         {.value = "accent", .label = "Accent"}, {.value = "yellow", .label = "Yellow"},
                         {.value = "green", .label = "Green"}, {.value = "red", .label = "Red"}},
                        settings_.get("editor.occurrences.enabled", true)
                            ? settings_.get("editor.occurrences.color", std::string("grey"))
                            : std::string("off"))
            .onSelect([this](const std::string& value) {
                settings_.set("editor.occurrences.enabled", value != "off");
                if (value != "off")
                    settings_.set("editor.occurrences.color", value);
            });
        numberChoice("How strongly", "editor.occurrences.opacity", 0.16, {{0.1, "Faint"}, {0.16, "Medium"}, {0.28, "Strong"}});
        note("A color of your own goes in settings.json, as \"editor.occurrences.color\": \"#rrggbb\".");
    } else if (section == "editor") {
        Rml::Element* familyRow = row("Font");
        tmui::TextField family(familyRow, {.placeholder = "JetBrains Mono (built in)",
                                           .value = settings_.getFromUser("editor.font.family", std::string()),
                                           .size = tmui::Size::Small});
        // After typing stops, so each letter doesn't look for a font
        auto timer = std::make_shared<int>(0);
        family.onChange([this, timer, alive = std::weak_ptr<char>(alive_)](const std::string& value) {
            timers_->restart(*timer, std::chrono::milliseconds(700), [this, value, alive] {
                if (!alive.expired())
                    settings_.set("editor.font.family", value);
            });
        });
        note("A monospace font installed on this computer, by name (like Fira Code), or a .ttf or .otf file. Empty is "
             "CodeMan's own.");
        numberChoice("Font size", "editor.font.size", 0,
                     {{0, "Default"}, {12, "12"}, {13, "13"}, {14, "14"}, {15, "15"}, {16, "16"}, {18, "18"}, {20, "20"}});
        numberChoice("Line height", "editor.font.lineHeight", 0,
                     {{0, "Default"}, {1.2, "1.2"}, {1.4, "1.4"}, {1.6, "1.6"}, {1.8, "1.8"}});
        tmui::Segmented(row("Tab size"), {{.value = "2", .label = "2"}, {.value = "4", .label = "4"}, {.value = "8", .label = "8"}},
                        std::to_string(settings_.get("editor.tabSize", 4)))
            .onSelect([this](const std::string& value) { settings_.set("editor.tabSize", std::stoi(value)); });
        toggle("Tab key inserts spaces", "editor.insertSpaces", true);
        toggle("Soft-wrap lines", "editor.softWrap", false);
        toggle("Line numbers", "editor.lineNumbers", true);
        toggle("Show whitespace", "editor.showWhitespace", false);
        toggle("Indent guides", "editor.indentGuides", true);
        toggle("Highlight the caret's line", "editor.highlightCurrentLine", true);
        toggle("Caret blinks", "editor.caretBlink", true);
        toggle("Close brackets and quotes", "editor.autoCloseBrackets", true);
        toggle("Inlay hints", "editor.inlayHints", true);
    } else if (section == "files") {
        tmui::Segmented(row("Save files"),
                        {{.value = "afterDelayAndFocusLoss", .label = "Pause or focus loss"},
                         {.value = "afterDelay", .label = "After a pause"},
                         {.value = "onFocusLoss", .label = "On focus loss"},
                         {.value = "off", .label = "Only by hand"}},
                        settings_.get("files.autoSave", std::string("afterDelayAndFocusLoss")))
            .onSelect([this](const std::string& value) { settings_.set("files.autoSave", value); });
        toggle("Trim trailing whitespace on save", "files.trimTrailingWhitespace", false);
        toggle("End files with a line break on save", "files.insertFinalNewline", false);
        note("Excluded files, language servers, build tools and the rest are in settings.json. A project can have its "
             "own in .codeman/settings.json.");
    }
}

void Workbench::renderKeymapSettings(Rml::Element* body)
{
    tmui::SearchField search(body, {.placeholder = "Search commands or keys", .query = keymapQuery_, .size = tmui::Size::Small});
    Rml::Element* list = addDiv(body, "cm-keymap-list");
    addDiv(body, "tm-caption tm-muted")
        ->SetInnerRML(escapeRml("Click a command, then press its new keys. Backspace removes its shortcut."));
    auto render = std::make_shared<std::function<void()>>();
    *render = [this, list, render]() {
        list->SetInnerRML("");
        auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return text;
        };
        const std::string query = lower(keymapQuery_);
        const nlohmann::json overrides = settings_.userValue("keybindings");
        std::vector<const Command*> shown;
        for (const Command& command : commands_.all()) {
            std::string keys;
            for (const Keymap::Binding& b : keymap_.bindings())
                if (b.command == command.id)
                    keys += " " + b.chord.text();
            if (query.empty() || lower(command.title + " " + command.category + " " + command.id + keys).find(query) != std::string::npos)
                shown.push_back(&command);
        }
        std::sort(shown.begin(), shown.end(), [](const Command* a, const Command* b) {
            return std::tie(a->category, a->title) < std::tie(b->category, b->title);
        });
        if (shown.size() > 300)
            shown.resize(300);
        for (const Command* command : shown) {
            Rml::Element* r = addDiv(list, "cm-keymap-row");
            r->SetAttribute("data-command", command->id);
            addDiv(r, "tm-body cm-keymap-title")->SetInnerRML(escapeRml(command->title));
            addDiv(r, "tm-caption tm-muted")->SetInnerRML(escapeRml(command->category));
            // Its shortcuts, and any other command on the same keys
            std::string keys, clash;
            for (const Keymap::Binding& b : keymap_.bindings()) {
                if (b.command != command->id)
                    continue;
                keys += (keys.empty() ? "" : ", ") + b.chord.text();
                for (const Keymap::Binding& other : keymap_.bindings())
                    if (other.command != command->id && other.chord == b.chord && !other.passive && !b.passive)
                        if (const Command* c = commands_.find(other.command))
                            clash = "Also " + c->title;
            }
            Rml::Element* keysElement = addDiv(r, "tm-numeric tm-caption cm-keymap-keys");
            keysElement->SetInnerRML(escapeRml(keys.empty() ? "None" : keys));
            if (!clash.empty())
                addDiv(r, "tm-caption cm-keymap-clash")->SetInnerRML(escapeRml(clash));
            const std::string id = command->id;
            if (overrides.is_object() && overrides.contains(id))
                tmui::Button(r, "Reset", {.variant = tmui::Variant::Ghost, .size = tmui::Size::Small})
                    .onClick([this, id, render] {
                        nlohmann::json kb = settings_.userValue("keybindings");
                        if (kb.is_object())
                            kb.erase(id);
                        settings_.set("keybindings", kb.is_object() ? kb : nlohmann::json::object());
                        app_.post([render] { (*render)(); });
                    });
            listen(r, Rml::EventId::Click, [r, keysElement](Rml::Event& event) {
                for (Rml::Element* e = event.GetTargetElement(); e && e != r; e = e->GetParentNode())
                    if (e->GetTagName() == "tm-button")
                        return;
                r->SetClass("cm-recording", true);
                keysElement->SetInnerRML("Press keys…");
                r->Focus();
            });
            listen(r, Rml::EventId::Blur, [this, r, render](Rml::Event&) {
                if (r->IsClassSet("cm-recording"))
                    app_.post([render] { (*render)(); });
            });
            listen(r, Rml::EventId::Keydown, [this, r, id, keysElement, render](Rml::Event& event) {
                const KeyChord chord = KeyChord::fromEvent(event);
                using namespace Rml::Input;
                if (!r->IsClassSet("cm-recording")) {
                    if (chord.key == KI_RETURN && chord.modifiers == 0) {
                        r->SetClass("cm-recording", true);
                        keysElement->SetInnerRML("Press keys…");
                        event.StopPropagation();
                    }
                    return;
                }
                event.StopPropagation();
                // Modifiers alone wait for the key that goes with them
                if (chord.key == KI_LCONTROL || chord.key == KI_RCONTROL || chord.key == KI_LSHIFT || chord.key == KI_RSHIFT ||
                    chord.key == KI_LMENU || chord.key == KI_RMENU || chord.key == KI_LMETA || chord.key == KI_RMETA ||
                    chord.key == KI_LWIN || chord.key == KI_RWIN || chord.key == KI_UNKNOWN)
                    return;
                nlohmann::json kb = settings_.userValue("keybindings");
                if (!kb.is_object())
                    kb = nlohmann::json::object();
                kb[id] = (chord.key == KI_BACK || chord.key == KI_DELETE) && chord.modifiers == 0 ? std::string() : chord.text();
                r->SetClass("cm-recording", false);
                settings_.set("keybindings", kb);
                app_.post([render] { (*render)(); });
            });
        }
        if (shown.empty())
            addDiv(list, "tm-body tm-muted")->SetInnerRML("No command matches");
    };
    search.onChange([this, render](const std::string& value) {
        keymapQuery_ = value;
        (*render)();
    });
    (*render)();
}

void Workbench::showAbout()
{
    std::string version = std::string("Version ") + kVersion;
    if (*kBuildId)
        version += std::string(" (") + kBuildId + ")";
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "CodeMan",
                         // Two lines at most: the kit's dialog clips a longer text (DEVELOPING.md, traps)
                         .description = version + ", " + app_.window().rendererName() +
                                        ". An IDE for C, C++, Java and Kotlin. MIT License; what's built in is in "
                                        "THIRD_PARTY_NOTICES.md."});
    // A dialog's actions don't close it themselves
    dialog.addAction("OK", {.variant = tmui::Variant::Primary}, [dialog]() mutable { dialog.close(); });
}

// --- Welcome screen and projects ---

void Workbench::showWelcome()
{
    document_->GetElementById("welcome")->SetClass("cm-hidden", hasProject());
    document_->GetElementById("workspace")->SetClass("cm-hidden", !hasProject());
    const std::string name = hasProject() ? root_.filename().string() : "";
    setText(document_->GetElementById("project-name"), name);
    document_->GetElementById("project-widget")->SetClass("cm-hidden", !hasProject());
    // The badge: the name's first letters (two words, or a camel-case pair), tinted by a hash of the name
    std::string initials;
    for (std::size_t i = 0; i < name.size() && initials.size() < 2; ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        const bool wordStart = i == 0 || name[i - 1] == '-' || name[i - 1] == '_' || name[i - 1] == ' ' || name[i - 1] == '.' ||
                               (std::isupper(c) && std::islower(static_cast<unsigned char>(name[i - 1])));
        if (std::isalnum(c) && wordStart)
            initials += char(std::toupper(c));
    }
    if (initials.size() < 2 && name.size() > 1 && std::isalnum(static_cast<unsigned char>(name[1])))
        initials = std::string(1, char(std::toupper(static_cast<unsigned char>(name[0])))) +
                   char(std::toupper(static_cast<unsigned char>(name[1])));
    Rml::Element* badge = document_->GetElementById("project-badge");
    setText(badge, initials);
    std::size_t hash = 0;
    for (char c : name)
        hash = hash * 31 + static_cast<unsigned char>(c);
    for (int tone = 0; tone < 5; ++tone)
        badge->SetClass("cm-tone-" + std::to_string(tone), std::size_t(tone) == hash % 5);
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
    servers_->setRoot(root_);

    sessionFile_ = sessionFileFor(dataDir_, root_);
    const Session session = loadSession(sessionFile_);
    recentFiles_ = session.recentFiles;
    // Before the files open, so the language servers start with compile_commands.json
    cmake_->setStateFolder(sessionFile_.parent_path());
    cmake_->setRoot(root_, session.cmakeProfile, session.trusted);
    gitAllowedCommands_ = session.gitAllowedCommands;
    jdks_ = findAllJdks();
    projectJdk_ = session.jdk;
    projectTrusted_ = session.trusted;
    servers_->setStateFolder(sessionFile_.parent_path());
    servers_->setTrusted(projectTrusted_);
    javaModule_.clear();
    reloadJavaBuild();
    recentLocations_.clear();
    for (const nlohmann::json& l : session.recentLocations)
        if (l.is_object() && l.value("path", std::string()).size() > 0) {
            const fs::path rel = fs::path(l.value("path", std::string())).lexically_normal();
            if (rel.is_absolute() || (!rel.empty() && *rel.begin() == ".."))
                continue; // the session's own: inside the project only
            recentLocations_.push_back({root_ / rel, l.value("line", std::size_t(0)), l.value("changed", false)});
        }
    builds_->reset();
    builds_->setTarget(session.buildTarget);
    tests_->reset();
    testsListedAfter_ = -1;
    debugs_->reset();
    breakpoints_ = Breakpoints::fromJson(session.breakpoints, root_);
    debugs_->setWatches(session.watches);
    runs_->reset();
    {
        std::vector<RunConfiguration> configs;
        if (session.runConfigurations.is_array())
            for (const nlohmann::json& c : session.runConfigurations)
                if (RunConfiguration config = RunConfiguration::fromJson(c); !config.name.empty())
                    configs.push_back(std::move(config));
        runs_->setConfigurations(std::move(configs));
        javaRun_ = {};
        if (session.javaRun.is_object())
            javaRun_ = {.task = session.javaRun.value("task", true),
                        .name = session.javaRun.value("name", std::string()),
                        .module = session.javaRun.value("module", std::string())};
        if (runs_->find(session.runConfiguration))
            runs_->select(session.runConfiguration);
        else if (session.buildTarget.empty() && !runs_->configurations().empty())
            runs_->select(runs_->configurations().front().name);
    }
    if (cmake_->active() && !cmake_->trusted())
        message(cmake_->kind() == CMakeProjects::Kind::Makefile
                    ? "This is a Makefile project. CodeMan won't run make until you trust it: Reload Makefile Project, "
                      "or Trust and Load in the Makefile window."
                    : "This is a CMake project. CodeMan won't run its CMake files until you trust it: Reload CMake "
                      "Project, or Trust and Configure in the CMake window.");
    else if (!projectTrusted_ && isJavaBuildProject(root_))
        message("This is a Gradle or Maven project. JDT LS won't import its build, which runs the build's scripts, until "
                "you trust it. Until then Java files are read on their own.",
                "Trust Project", [this] { trustProject(); });

    project_->setRoot(root_, excludes());
    project_->tree()->expandPaths(session.expandedFolders);
    project_->refresh({});
    setProjectView("Project");
    if (session.toolWindows.is_object()) {
        tools_->load(session.toolWindows);
    } else {
        // A session from before the tool-window bars
        tools_->load(nullptr);
        tools_->setSize(Dock::Left, session.projectWidth);
        if (session.projectVisible)
            tools_->show("project", false);
    }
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

    vcs_->setRoot(root_);
    if (!vcs_->blocked().empty())
        message("Git is off for this project: " + vcs_->blocked());
    watcher_ = FileWatcher::start(
        root_, [this](std::function<void()> task) { app_.post(std::move(task)); },
        [this](const std::set<fs::path>& folders) { onDiskChange(folders); });
    if (!watcher_)
        status("Not watching the project for changes; use Reload from Disk in the tree");
    startScan();
    extensionEvent(ExtensionEvent::Kind::ProjectOpened, root_);
    return true;
}

void Workbench::closeProject()
{
    if (!hasProject())
        return;
    extensionEvent(ExtensionEvent::Kind::ProjectClosed, {});
    quick_.close();
    findInFiles_->close();
    saveSessionNow();
    tools_->hideAll();
    insight_->hideHover();
    completion_->hide();
    completion_->hideSignature();
    editors_->closeAll();
    tests_->reset();
    debugs_->reset();
    terminalView_->closeAll();
    vcs_->setRoot({});
    lineChangeKeys_.clear();
    debugs_->setWatches({});
    breakpoints_.clear();
    runs_->reset();
    builds_->reset();
    cmake_->setRoot({}, {}, false);
    servers_->setRoot({});
    navigationBack_.clear();
    navigationForward_.clear();
    watcher_.reset();
    project_->clear();
    index_.setFiles({});
    symbolCancel_->store(true);
    symbols_.set({});
    rebuildSymbols_ = false;
    taskRunner_->stop();
    tasksLoading_ = false;
    javaBuild_ = {};
    gradleTasks_.clear();
    tasksError_.clear();
    javaModule_.clear();
    javaRun_ = {};
    renderJavaBuild();
    recentLocations_.clear();
    lastPlace_.clear();
    ++generation_;
    root_.clear();
    recentFiles_.clear();
    pendingScroll_.clear();
    settings_.loadProject({});
    status("");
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
    session.projectWidth = tools_->size(tools_->dock("project"));
    session.splitRatio = editors_->splitRatio();
    session.projectVisible = tools_->visible("project");
    session.toolWindows = tools_->save();
    session.trusted = projectTrusted_ || cmake_->trusted();
    session.gitAllowedCommands = gitAllowedCommands_;
    session.jdk = projectJdk_.string();
    session.recentLocations = nlohmann::json::array();
    for (const RecentLocation& l : recentLocations_) {
        const fs::path rel = l.path.lexically_relative(root_);
        if (!rel.empty() && *rel.begin() != "..")
            session.recentLocations.push_back({{"path", rel.generic_string()}, {"line", l.line}, {"changed", l.changed}});
    }
    if (const CMakeProfile* profile = cmake_->profile())
        session.cmakeProfile = profile->name;
    session.buildTarget = builds_->target();
    session.runConfigurations = nlohmann::json::array();
    for (const RunConfiguration& c : runs_->configurations())
        session.runConfigurations.push_back(c.toJson());
    if (const RunConfiguration* config = runs_->selected())
        session.runConfiguration = config->name;
    if (!javaRun_.name.empty())
        session.javaRun = {{"task", javaRun_.task}, {"name", javaRun_.name}, {"module", javaRun_.module}};
    session.breakpoints = breakpoints_.toJson(root_);
    session.watches = debugs_->watches();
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
    editors_->open(path);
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

void Workbench::showBuildTarget()
{
    Rml::Element* widget = document_->GetElementById("build-target");
    if (!widget || !builds_ || !runs_)
        return;
    const bool java = javaRunMode();
    const bool show = hasProject() && (cmake_->active() || java);
    const bool busy = builds_->busy() || runs_->busy() || (tests_ && tests_->busy()) || (debugs_ && debugs_->busy());
    const JavaRunChoice choice = java ? javaRunChoice() : JavaRunChoice{};
    widget->SetClass("cm-hidden", !show);
    document_->GetElementById("build-button")->SetClass("cm-hidden", !show || builds_->busy());
    document_->GetElementById("run-button")->SetClass("cm-hidden", !show || (!java && !runs_->selected()));
    document_->GetElementById("debug-button")->SetClass("cm-hidden", !show || (java ? choice.task : !runs_->selected()));
    document_->GetElementById("build-stop-button")->SetClass("cm-hidden", !show || !busy);
    // "demo | Debug": the run configuration, or the build target; and the profile, when there's a choice. In a
    // Gradle or Maven project: the task or main class Run runs
    std::string label;
    if (java)
        label = javaRunLabel(choice);
    else if (const RunConfiguration* config = runs_->selected())
        label = config->name;
    else
        label = builds_->target().empty() ? "All Targets" : builds_->target();
    if (!java && cmake_->profiles().size() > 1 && cmake_->profile())
        label += " | " + cmake_->profile()->displayName;
    Rml::Element* name = document_->GetElementById("build-target-name");
    const std::string text = escapeRml(label);
    if (name->GetInnerRML() != text)
        name->SetInnerRML(text);
    Rml::Element* icon = widget->GetChild(0);
    const std::string source = java ? (choice.task ? "codeman://icons/build-tool.svg" : "codeman://icons/run.svg")
                               : runs_->selected() ? "codeman://icons/run.svg" : "codeman://icons/build.svg";
    if (icon && icon->GetAttribute<Rml::String>("src", "") != source)
        icon->SetAttribute("src", source);
}

// --- Running Gradle and Maven from the top bar ---

bool Workbench::javaRunMode() const
{
    return hasProject() && !cmake_->active() && javaBuild_.kind != JavaBuildKind::None;
}

std::vector<Workbench::JavaRunChoice> Workbench::javaRunChoices() const
{
    std::vector<JavaRunChoice> out;
    auto add = [&](JavaRunChoice c) {
        if (std::find(out.begin(), out.end(), c) == out.end())
            out.push_back(std::move(c));
    };
    // The one chosen first, then what runs the program (Gradle's application tasks), then the everyday tasks
    if (!javaRun_.name.empty() && (javaRun_.task || runs_->find(javaRun_.name)))
        add(javaRun_);
    if (javaBuild_.kind == JavaBuildKind::Gradle) {
        for (const GradleTask& t : gradleTasks_)
            if (t.group.rfind("Application", 0) == 0)
                add({.task = true, .name = t.name});
        for (const char* name : {"build", "test", "clean"})
            if (gradleTasks_.empty() || std::any_of(gradleTasks_.begin(), gradleTasks_.end(),
                                                    [&](const GradleTask& t) { return t.name == name; }))
                add({.task = true, .name = name});
    } else {
        for (const std::string& phase : mavenPhases())
            add({.task = true, .name = phase});
    }
    for (const RunConfiguration& c : runs_->configurations())
        if (c.java())
            add({.task = false, .name = c.name});
    return out;
}

Workbench::JavaRunChoice Workbench::javaRunChoice() const
{
    if (!javaRun_.name.empty() && (javaRun_.task || runs_->find(javaRun_.name)))
        return javaRun_;
    if (javaBuild_.kind == JavaBuildKind::Gradle) {
        // The application plugin's "run", in whichever module has it
        for (const GradleTask& t : gradleTasks_)
            if (t.group.rfind("Application", 0) == 0 &&
                (t.name == "run" || (t.name.size() > 4 && t.name.compare(t.name.size() - 4, 4, ":run") == 0)))
                return {.task = true, .name = t.name};
    }
    for (const RunConfiguration& c : runs_->configurations())
        if (c.java())
            return {.task = false, .name = c.name};
    return {.task = true, .name = javaBuild_.kind == JavaBuildKind::Maven ? "package" : "build"};
}

void Workbench::chooseJavaRun(JavaRunChoice choice)
{
    if (choice == javaRun_)
        return;
    javaRun_ = std::move(choice);
    showBuildTarget();
    saveSessionNow();
}

bool Workbench::runJavaChoice()
{
    const JavaRunChoice choice = javaRunChoice();
    if (choice.task) {
        if (!runJavaGoals({choice.name}, choice.module))
            return false;
        chooseJavaRun(choice);
        return true;
    }
    if (!runs_->find(choice.name))
        return false;
    runs_->select(choice.name);
    chooseJavaRun(choice);
    saveQuietly();
    if (!runs_->run())
        return false;
    tools_->show("run", false);
    return true;
}

std::string Workbench::javaRunLabel(const JavaRunChoice& choice) const
{
    return choice.module.empty() ? choice.name : choice.name + " (" + choice.module + ")";
}

void Workbench::openJavaRunMenu(Rml::Element* anchor)
{
    const JavaRunChoice chosen = javaRunChoice();
    const bool gradle = javaBuild_.kind == JavaBuildKind::Gradle;
    std::vector<tmui::MenuItem> items;
    for (const JavaRunChoice& c : javaRunChoices()) {
        std::string detail;
        if (c.task) {
            for (const GradleTask& t : gradleTasks_)
                if (t.name == c.name)
                    detail = t.description;
            if (detail.empty())
                detail = gradle ? "Gradle task" : "Maven phase";
        } else if (const RunConfiguration* config = runs_->find(c.name)) {
            detail = config->mainClass;
        }
        if (detail.size() > 48)
            detail = detail.substr(0, 47) + "…";
        items.push_back({.text = javaRunLabel(c),
                         .onClick = [this, c] { chooseJavaRun(c); },
                         .icon = c.task ? "codeman://icons/build-tool.svg" : "codeman://icons/run.svg",
                         .trailingText = detail,
                         .selected = c == chosen});
    }
    if (gradle && tasksLoading_)
        items.push_back({.text = "Loading the tasks…", .enabled = false});
    items.push_back({.text = gradle ? "All Tasks…" : "All Phases…", .onClick = [this] { tools_->show("javabuild", true); },
                     .icon = "codeman://icons/build-tool.svg"});
    if (std::any_of(runs_->configurations().begin(), runs_->configurations().end(), [](const RunConfiguration& c) { return c.java(); }))
        items.push_back({.text = "Edit Configurations…", .onClick = [this] { editRunConfigurations(); }, .icon = "edit-2"});
    anchor->SetClass("cm-open", true);
    const Rml::ObserverPtr<Rml::Element> weak = anchor->GetObserverPtr();
    tmui::openMenu(anchor, std::move(items), {.offsetY = 2.f, .minWidth = 300.f, .onClose = [weak] {
                                                  if (weak)
                                                      weak->SetClass("cm-open", false);
                                              }});
}

void Workbench::openBuildTargetMenu(Rml::Element* anchor)
{
    if (anchor && javaRunMode()) {
        openJavaRunMenu(anchor);
        return;
    }
    if (!anchor || !hasProject() || !cmake_->active())
        return;
    std::vector<tmui::MenuItem> items;
    // Run configurations: Run runs it, Build builds its target
    const RunConfiguration* chosen = runs_->selected();
    for (const RunConfiguration& c : runs_->configurations())
        items.push_back({.text = c.name,
                         .onClick = [this, name = c.name] { runs_->select(name); saveSessionNow(); },
                         .icon = "codeman://icons/run.svg",
                         .trailingText = c.target == c.name ? std::string() : c.target,
                         .selected = chosen && chosen->name == c.name});
    // Targets that only build
    auto buildOnly = [this](const std::string& target) {
        runs_->select("");
        builds_->setTarget(target);
        saveSessionNow();
    };
    items.push_back({.text = "All Targets", .onClick = [buildOnly] { buildOnly(""); },
                     .icon = "codeman://icons/build.svg", .selected = !chosen && builds_->target().empty()});
    for (const CMakeTarget* t : builds_->targets())
        if (t->type != "EXECUTABLE")
            items.push_back({.text = t->name, .onClick = [buildOnly, name = t->name] { buildOnly(name); },
                             .icon = "codeman://icons/build.svg",
                             .trailingText = describeTargetType(t->type),
                             .selected = !chosen && builds_->target() == t->name});
    if (cmake_->model().targets.empty())
        items.push_back({.text = cmake_->busy() ? "Loading…" : "No targets yet: reload the project",
                         .enabled = false});
    // Profiles, when there's a choice
    if (cmake_->profiles().size() > 1)
        for (const CMakeProfile& p : cmake_->profiles())
            items.push_back({.text = "Profile: " + p.displayName,
                             .onClick = [this, name = p.name] { cmake_->setProfile(name); saveSessionNow(); },
                             .icon = "codeman://icons/file-cmake.svg",
                             .selected = cmake_->profile() && cmake_->profile()->name == p.name});
    items.push_back({.text = "Edit Configurations…", .onClick = [this] { editRunConfigurations(); },
                     .icon = "edit-2", .enabled = !runs_->configurations().empty()});
    anchor->SetClass("cm-open", true);
    tmui::openMenu(anchor, std::move(items),
                   {.offsetY = 2.f, .minWidth = 280.f, .onClose = [anchor] { anchor->SetClass("cm-open", false); }});
}

void Workbench::startBuild(BuildAction action, std::optional<std::string> target)
{
    if (!hasProject())
        return;
    if (!cmake_->active() && javaBuild_.kind != JavaBuildKind::None) {
        // Gradle's build, Maven's package; Rebuild cleans first
        const std::string goal = javaBuild_.kind == JavaBuildKind::Gradle ? "build" : "package";
        if (action == BuildAction::Clean)
            runJavaGoals({"clean"});
        else if (action == BuildAction::Rebuild)
            runJavaGoals({"clean", goal});
        else
            runJavaGoals({goal});
        return;
    }
    // Building reads the files from disk
    saveQuietly();
    if (builds_->build(target ? *target : builds_->target(), action))
        tools_->show("build", false);
    else if (cmake_->state() == CMakeProjects::State::Untrusted)
        tools_->show("cmake", false);
}

void Workbench::startRun()
{
    if (!hasProject())
        return;
    if (javaRunMode()) {
        runJavaChoice();
        return;
    }
    saveQuietly();
    if (runs_->run())
        tools_->show("run", false);
    else if (cmake_->state() == CMakeProjects::State::Untrusted)
        tools_->show("cmake", false);
}

void Workbench::showToolchains()
{
    const std::vector<Toolchain>& all = cmake_->toolchains(true);
    const std::string current = settings_.getFromUser("cmake.toolchain", std::string());
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(),
        {.title = "Toolchains",
         .description = "The compilers CMake projects are configured with. Each toolchain builds in folders of its "
                        "own (cmake-build-debug-gcc-13). Presets choose their own compilers.",
         .maxWidth = 560.f});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* list = addDiv(content, "cm-toolchains");
    auto choice = std::make_shared<std::string>(current);
    auto option = [&](const std::string& id, const std::string& label, const std::string& detail) {
        Rml::Element* row = addDiv(list, "cm-toolchain-row");
        tmui::Radio(row, "toolchain", id.empty() ? "default" : id, label, id == current)
            .onChange([choice, id](bool on) {
                if (on)
                    *choice = id;
            });
        Rml::Element* text = addDiv(row, "tm-caption tm-muted cm-toolchain-detail");
        text->SetInnerRML(escapeRml(detail));
    };
    option("", "Default", "CMake chooses: cc and c++ on PATH, or Visual Studio");
    for (const Toolchain& t : all)
        option(t.id, t.name,
               t.kind == Toolchain::Kind::MSVC ? t.vcvars.string()
                                               : t.cxxCompiler.string() + (t.cCompiler.empty() ? "" : ", " + t.cCompiler.string()));
    if (!current.empty() && !findToolchain(all, current))
        option(current, current, "Not on this system: CMake chooses until it's back");
    Rml::Element* tools = addDiv(content, "tm-caption tm-muted cm-toolchain-tools");
    const std::string ninja = findOnPath("ninja"), make = findOnPath("make");
    tools->SetInnerRML(escapeRml("Ninja: " + (ninja.empty() ? std::string("not found") : ninja) +
                                 ". Make: " + (make.empty() ? std::string("not found") : make) +
                                 ". New build folders use Ninja when it's there."));
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction("Save", {.variant = tmui::Variant::Primary}, [this, choice, dialog]() mutable {
        dialog.close();
        if (*choice != settings_.getFromUser("cmake.toolchain", std::string()))
            settings_.set("cmake.toolchain", *choice);
    });
}

void Workbench::showTests()
{
    if (testsRenderPending_)
        return;
    testsRenderPending_ = true;
    // Once a frame, however many results came
    app_.post([this, alive = std::weak_ptr<char>(alive_)] {
        if (alive.expired())
            return;
        testsRenderPending_ = false;
        testsView_->show(*tests_);
    });
}

void Workbench::showDebug()
{
    if (debugRenderPending_)
        return;
    debugRenderPending_ = true;
    // Once a frame, however many answers came
    app_.post([this, alive = std::weak_ptr<char>(alive_)] {
        if (alive.expired())
            return;
        debugRenderPending_ = false;
        debugView_->show(*debugs_);
        showInlineValues();
    });
}

void Workbench::showInlineValues()
{
    const auto [file, line] = debugs_->location();
    const bool on = settings_.get("debugger.inlineValues", true);
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g)) {
            std::vector<EditorElement::LineValue> values;
            if (on && line > 0 && tab->path == file && !tab->dirty()) {
                const TextBuffer& buffer = tab->editor->buffer();
                const int last = std::min(line - 1, int(buffer.lineCount()) - 1);
                const int first = std::max(0, last - 80);
                std::vector<std::string> lines;
                for (int i = first; i <= last; ++i)
                    lines.push_back(buffer.lineText(std::size_t(i)));
                for (const auto& [at, text] : inlineValues(lines, first, debugs_->frameValues()))
                    values.push_back({std::size_t(at), text});
            }
            tab->editor->setLineValues(std::move(values));
        }
}

std::string Workbench::expressionAtCaret(const EditorTab& tab) const
{
    EditorElement* editor = tab.editor;
    const TextBuffer& buffer = editor->buffer();
    const Selection& s = editor->model().primary();
    if (!s.empty()) {
        // The selection, if it's on one line
        const std::string text = buffer.text(s.from(), s.to() - s.from());
        if (text.find('\n') == std::string::npos)
            return trim(text);
    }
    const std::size_t line = buffer.lineOf(editor->caret());
    return expressionAt(buffer.lineText(line), editor->caret() - buffer.lineStart(line));
}

void Workbench::addWatch(const std::string& expression)
{
    const std::string text = trim(expression);
    if (text.empty())
        return;
    debugs_->addWatch(text);
    saveSessionNow();
    debugView_->showPane(DebugView::Pane::Debugger);
    tools_->show("debug", false);
}

void Workbench::editWatch(int index)
{
    if (index < 0 || std::size_t(index) >= debugs_->watches().size())
        return;
    tmui::editText(app_.context(),
                   {.label = "Watch", .value = debugs_->watches()[std::size_t(index)], .hint = "Empty removes it"},
                   [this, index](const std::string& value) {
                       debugs_->editWatch(std::size_t(index), trim(value));
                       saveSessionNow();
                       return true;
                   });
}

void Workbench::setValue(const std::string& path)
{
    for (const Debugs::Row& row : debugs_->rows()) {
        if (row.path != path || row.parent <= 0)
            continue;
        tmui::editText(app_.context(),
                       {.label = "Set " + row.variable.name, .value = row.variable.value,
                        .hint = "An expression in the program's language: 42, x + 1, 'a'"},
                       [this, path](const std::string& value) {
                           debugs_->setValue(path, trim(value), [this](const std::string& error) {
                               if (!error.empty())
                                   message("Couldn't set the value: " + error);
                           });
                           return true;
                       });
        return;
    }
}

bool Workbench::debugHover(EditorTab& tab, std::size_t offset, std::function<void(const std::string&)> show)
{
    if (!debugs_->paused())
        return false;
    const TextBuffer& buffer = tab.editor->buffer();
    const std::size_t line = buffer.lineOf(offset);
    const std::string expression = expressionAt(buffer.lineText(line), offset - buffer.lineStart(line));
    if (expression.empty())
        return false;
    // Not a value (a type, a function): the language server says what it is
    return debugs_->evaluate(expression, "hover", [show](const Debugs::Variable& result, const std::string& error) {
        if (!error.empty() || result.value.empty()) {
            show({});
            return;
        }
        std::string markdown = "```cpp\n" + result.name + " = " + result.value + "\n```";
        if (!result.type.empty())
            markdown += "\n\n*" + result.type + "*";
        show(markdown);
    });
}

void Workbench::evaluateExpression()
{
    struct Form {
        tmui::TextField expression;
        Rml::Element* result = nullptr;
        std::string last;
    };
    auto form = std::make_shared<Form>();
    std::string initial;
    if (EditorTab* tab = editors_->active())
        initial = expressionAtCaret(*tab);
    tmui::Dialog dialog = tmui::Dialog::open(app_.context(), {.title = "Evaluate Expression",
                                                              .description = "In the chosen frame, in the program's language.",
                                                              .maxWidth = 560.f});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* fields = addDiv(content, "cm-run-config-fields cm-evaluate-fields");
    form->expression = tmui::TextField(fields, {.label = "Expression", .placeholder = "p.x * 2", .value = initial});
    form->result = addDiv(fields, "cm-evaluate-result tm-body");
    auto run = [this, form] {
        const std::string expression = trim(form->expression.value());
        if (expression.empty())
            return;
        form->last = expression;
        form->result->SetInnerRML("<span class=\"tm-muted\">Evaluating\u2026</span>");
        const std::weak_ptr<Form> weak = form;
        const bool asked = debugs_->evaluate(expression, "watch", [weak](const Debugs::Variable& result, const std::string& error) {
            const std::shared_ptr<Form> form = weak.lock();
            if (!form || !form->result)
                return;
            if (!error.empty())
                form->result->SetInnerRML("<span class=\"cm-evaluate-error\">" + escapeRml(error) + "</span>");
            else
                form->result->SetInnerRML("<span class=\"cm-evaluate-value\">= " + escapeRml(result.value) + "</span>" +
                                          (result.type.empty() ? "" : "<span class=\"tm-caption tm-faint\"> " +
                                                                          escapeRml(result.type) + "</span>"));
        });
        if (!asked)
            form->result->SetInnerRML("<span class=\"cm-evaluate-error\">The program isn't paused.</span>");
    };
    form->expression.onSubmit([run](const std::string&) { run(); });
    dialog.addAction("Add to Watches", {.variant = tmui::Variant::Ghost}, [this, form, dialog]() mutable {
        const std::string expression = trim(form->expression.value());
        dialog.close();
        addWatch(expression);
    });
    dialog.addAction("Close", {.variant = tmui::Variant::Secondary}, [form, dialog]() mutable {
        form->result = nullptr;
        dialog.close();
    });
    dialog.addAction("Evaluate", {.variant = tmui::Variant::Primary}, run);
    form->expression.focus();
    if (!initial.empty())
        run();
}

void Workbench::startDebug()
{
    if (!hasProject())
        return;
    // In a Gradle or Maven project the top bar's choice says which main class
    if (javaRunMode()) {
        const JavaRunChoice choice = javaRunChoice();
        if (choice.task) {
            message("A Gradle or Maven task doesn't run under the debugger: choose a main class to debug");
            return;
        }
        runs_->select(choice.name);
        chooseJavaRun(choice);
    }
    const RunConfiguration* config = runs_->selected();
    if (!config) {
        message("Choose a run configuration to debug first");
        return;
    }
    if (config->java()) {
        saveQuietly();
        debugView_->showPane(DebugView::Pane::Debugger);
        startJavaDebug(*config);
        return;
    }
    if (cmake_->state() == CMakeProjects::State::Untrusted) {
        message("Debugging runs this project's code. " + cmake_->trustHint());
        tools_->show("cmake", false);
        return;
    }
    saveQuietly();
    // A session opens on the frames and variables; the build's output is in the Build window
    debugView_->showPane(DebugView::Pane::Debugger);
    // With no debugger, it starts once one is downloaded
    debugRetry_ = {};
    if (!debugs_->findAdapter(debugToolchain()))
        debugRetry_ = [this] { startDebug(); };
    if (debugs_->debug(*config, root_, debugToolchain()))
        tools_->show("debug", false);
}

DebugToolchain Workbench::debugToolchain() const
{
    const Toolchain* toolchain = cmake_->toolchain();
    if (!toolchain) {
        // The project's default compiler: what the system's is
#if defined(__APPLE__)
        return DebugToolchain::Clang;
#else
        return DebugToolchain::Gcc;
#endif
    }
    switch (toolchain->kind) {
    case Toolchain::Kind::MSVC:
        return DebugToolchain::Msvc;
    case Toolchain::Kind::Clang:
        return DebugToolchain::Clang;
    case Toolchain::Kind::GCC:
        break;
    }
    return DebugToolchain::Gcc;
}

std::vector<QuickItem> Workbench::processItems(const std::string& query, std::size_t count)
{
    struct Scored {
        int score;
        QuickItem item;
    };
    // The project's own programs first: what's being worked on is what gets attached to
    std::vector<fs::path> artifacts;
    for (const CMakeTarget& target : cmake_->model().targets)
        for (const fs::path& artifact : target.artifacts)
            artifacts.push_back(artifact.lexically_normal());
    std::vector<Scored> scored;
    for (const ProcessInfo& p : runningProcesses()) {
        const std::string id = std::to_string(p.pid);
        QuickItem item;
        item.section = "Processes";
        item.text = p.name + "  " + id;
        item.detail = p.command;
        int score = 0;
        if (!query.empty()) {
            if (query == id) {
                score = 100000;
            } else {
                FuzzyMatch match = fuzzyMatch(query, item.text);
                if (!match.matched) {
                    if (p.command.find(query) == std::string::npos)
                        continue;
                } else {
                    score = match.score;
                    item.positions = std::move(match.positions);
                }
            }
        }
        const bool ours = !p.executable.empty() &&
                          std::find(artifacts.begin(), artifacts.end(), p.executable.lexically_normal()) != artifacts.end();
        if (ours)
            item.section = "This project's programs";
        item.run = [this, pid = p.pid, name = p.name, exe = p.executable] {
            debugView_->showPane(DebugView::Pane::Debugger);
            debugRetry_ = {};
            if (!debugs_->findAdapter(debugToolchain()))
                debugRetry_ = [this, pid, name, exe] {
                    if (debugs_->attach(pid, name, exe, root_, debugToolchain()))
                        tools_->show("debug", false);
                };
            if (debugs_->attach(pid, name, exe, root_, debugToolchain()))
                tools_->show("debug", false);
        };
        scored.push_back({score + (ours ? 50000 : 0), std::move(item)});
    }
    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.score > b.score; });
    std::vector<QuickItem> items;
    for (std::size_t i = 0; i < scored.size() && i < count; ++i)
        items.push_back(std::move(scored[i].item));
    return items;
}

void Workbench::attachToProcess(std::string query)
{
    if (!hasProject())
        return;
    quick_.open("Attach to Process", "Name, process id or command line",
                [this](const std::string& q) { return processItems(q, 80); }, std::move(query));
}

void Workbench::toggleBreakpoint(const fs::path& file, std::size_t line)
{
    if (file.empty())
        return;
    breakpoints_.toggle(file, int(line));
    showBreakpoints(file);
    debugs_->breakpointsChanged(file);
    saveSessionNow();
}

void Workbench::showBreakpoints(const fs::path& file)
{
    const bool session = debugs_ && (debugs_->state() == Debugs::State::Running || debugs_->state() == Debugs::State::Paused);
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g)) {
            if (!file.empty() && tab->path != file)
                continue;
            std::vector<EditorElement::GutterBreakpoint> marks;
            for (const LineBreakpoint* b : breakpoints_.in(tab->path))
                marks.push_back({.line = std::size_t(b->line),
                                 .enabled = b->enabled,
                                 .unverified = session && b->enabled && !b->verified,
                                 .conditional = b->conditional(),
                                 .log = b->logpoint()});
            tab->editor->setBreakpoints(std::move(marks));
        }
    // The Debug window lists them
    if (debugView_)
        showDebug();
}

void Workbench::breakpointsEdited(const fs::path& file)
{
    showBreakpoints(file);
    if (!file.empty())
        debugs_->breakpointsChanged(file);
    saveSessionNow();
}

void Workbench::functionBreakpointsEdited()
{
    debugs_->functionBreakpointsChanged();
    showDebug();
    saveSessionNow();
}

namespace {

/** A line breakpoint's key ("L12:/p/a.cpp"): its file and line, or line -1 */
std::pair<fs::path, int> lineOfKey(const std::string& key)
{
    const std::size_t colon = key.find(':');
    if (key.size() < 3 || key[0] != 'L' || colon == std::string::npos)
        return {{}, -1};
    try {
        return {fs::path(key.substr(colon + 1)), std::stoi(key.substr(1, colon - 1))};
    } catch (const std::exception&) {
        return {{}, -1};
    }
}

} // namespace

void Workbench::openBreakpoint(const std::string& key)
{
    const auto [file, line] = lineOfKey(key);
    if (line >= 0)
        goTo(file, {line, 0}, true);
}

void Workbench::enableBreakpoint(const std::string& key, bool enabled)
{
    if (key == "Xthrown" || key == "Xcaught") {
        breakpoints_.setExceptions(key == "Xthrown" ? enabled : breakpoints_.exceptionsThrown(),
                                   key == "Xcaught" ? enabled : breakpoints_.exceptionsCaught());
        debugs_->exceptionBreakpointsChanged();
        showDebug();
        saveSessionNow();
    } else if (!key.empty() && key[0] == 'F') {
        if (breakpoints_.setFunctionEnabled(key.substr(1), enabled))
            functionBreakpointsEdited();
    } else if (const auto [file, line] = lineOfKey(key); line >= 0 && breakpoints_.setEnabled(file, line, enabled)) {
        breakpointsEdited(file);
    }
}

void Workbench::editBreakpoint(const std::string& key)
{
    if (!key.empty() && key[0] == 'F')
        editFunctionBreakpoint(key.substr(1));
    else if (const auto [file, line] = lineOfKey(key); line >= 0)
        editBreakpoint(file, std::size_t(line));
}

void Workbench::removeBreakpoint(const std::string& key)
{
    if (!key.empty() && key[0] == 'F') {
        breakpoints_.removeFunction(key.substr(1));
        functionBreakpointsEdited();
    } else if (const auto [file, line] = lineOfKey(key); line >= 0) {
        breakpoints_.remove(file, line);
        breakpointsEdited(file);
    }
}

void Workbench::removeAllBreakpoints()
{
    const std::vector<fs::path> files = breakpoints_.files();
    const bool functions = !breakpoints_.functions().empty();
    breakpoints_.clear();
    for (const fs::path& file : files)
        debugs_->breakpointsChanged(file);
    if (functions)
        debugs_->functionBreakpointsChanged();
    showBreakpoints();
    saveSessionNow();
}

void Workbench::editBreakpoint(const fs::path& file, std::size_t line)
{
    if (file.empty())
        return;
    const LineBreakpoint* found = breakpoints_.find(file, int(line));
    const LineBreakpoint was = found ? *found : LineBreakpoint{.file = file, .line = int(line)};
    struct Form {
        tmui::Checkbox enabled;
        tmui::TextField condition, hitCondition, logMessage;
    };
    auto form = std::make_shared<Form>();
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = (found ? "Breakpoint on " : "Add a Breakpoint on ") + file.filename().string() + ":" +
                                  std::to_string(line + 1),
                         .description = "Leave a field empty for a plain breakpoint.",
                         .maxWidth = 520.f,
                         .dismissOnOutsideClick = false});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* fields = addDiv(content, "cm-run-config-fields cm-breakpoint-fields");
    form->enabled = tmui::Checkbox(fields, "Enabled", was.enabled);
    form->condition = tmui::TextField(fields, {.label = "Condition",
                                               .placeholder = "i == 3",
                                               .supportingText = "Stops only when this is true, in the program's language",
                                               .value = was.condition});
    form->hitCondition = tmui::TextField(fields, {.label = "Hit count",
                                                  .placeholder = "1",
                                                  .supportingText = "Stops at this hit and after: 3 lets two go by",
                                                  .value = was.hitCondition});
    form->logMessage = tmui::TextField(fields, {.label = "Log message",
                                                .placeholder = "i is {i}",
                                                .supportingText = "Logs this to the console instead of stopping; {expressions} "
                                                                  "are replaced by their values",
                                                .value = was.logMessage});
    if (found)
        dialog.addAction("Remove", {.variant = tmui::Variant::Ghost}, [this, file, line, dialog]() mutable {
            dialog.close();
            breakpoints_.remove(file, int(line));
            breakpointsEdited(file);
        });
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction(found ? "Save" : "Add", {.variant = tmui::Variant::Primary}, [this, form, was, dialog]() mutable {
        LineBreakpoint b = was;
        b.enabled = form->enabled.checked();
        b.condition = trim(form->condition.value());
        b.hitCondition = trim(form->hitCondition.value());
        b.logMessage = trim(form->logMessage.value());
        if (!b.hitCondition.empty() && !validHitCondition(b.hitCondition)) {
            form->hitCondition.setError("A number from 1");
            return;
        }
        dialog.close();
        breakpoints_.add(b);
        breakpointsEdited(b.file);
    });
    form->condition.focus();
}

void Workbench::editFunctionBreakpoint(const std::string& name)
{
    const FunctionBreakpoint* found = name.empty() ? nullptr : breakpoints_.findFunction(name);
    const FunctionBreakpoint was = found ? *found : FunctionBreakpoint{};
    struct Form {
        tmui::TextField name, condition, hitCondition;
        tmui::Checkbox enabled;
    };
    auto form = std::make_shared<Form>();
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = found ? "Function Breakpoint" : "Add a Function Breakpoint",
                         .description = "Stops in every function of this name (each overload), wherever it is, even "
                                        "in code without its source.",
                         .maxWidth = 520.f,
                         .dismissOnOutsideClick = false});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* fields = addDiv(content, "cm-run-config-fields cm-breakpoint-fields");
    form->name = tmui::TextField(fields, {.label = "Function",
                                          .placeholder = "area, or Shape::area",
                                          .value = was.name});
    form->enabled = tmui::Checkbox(fields, "Enabled", was.enabled);
    form->condition = tmui::TextField(fields, {.label = "Condition",
                                               .placeholder = "n > 3",
                                               .supportingText = "Stops only when this is true",
                                               .value = was.condition});
    form->hitCondition = tmui::TextField(fields, {.label = "Hit count",
                                                  .placeholder = "1",
                                                  .supportingText = "Stops at this hit and after",
                                                  .value = was.hitCondition});
    if (found)
        dialog.addAction("Remove", {.variant = tmui::Variant::Ghost}, [this, name, dialog]() mutable {
            dialog.close();
            breakpoints_.removeFunction(name);
            functionBreakpointsEdited();
        });
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction(found ? "Save" : "Add", {.variant = tmui::Variant::Primary}, [this, form, name, dialog]() mutable {
        FunctionBreakpoint b;
        b.name = trim(form->name.value());
        b.enabled = form->enabled.checked();
        b.condition = trim(form->condition.value());
        b.hitCondition = trim(form->hitCondition.value());
        if (b.name.empty()) {
            form->name.setError("Name a function");
            return;
        }
        if (b.name != name && breakpoints_.findFunction(b.name)) {
            form->name.setError("There's one on this function already");
            return;
        }
        if (!b.hitCondition.empty() && !validHitCondition(b.hitCondition)) {
            form->hitCondition.setError("A number from 1");
            return;
        }
        dialog.close();
        if (!name.empty() && name != b.name)
            breakpoints_.removeFunction(name);
        breakpoints_.addFunction(b);
        functionBreakpointsEdited();
        // It shows in the Debug window's list
        debugView_->showPane(DebugView::Pane::Breakpoints);
        tools_->show("debug", false);
    });
    (found ? form->condition : form->name).focus();
}

void Workbench::showExecutionPoint()
{
    const auto [file, line] = debugs_->location();
    if (!file.empty() && line > 0) {
        std::error_code ec;
        if (fs::is_regular_file(file, ec))
            goTo(file, {line - 1, 0}, true);
    }
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            tab->editor->setExecutionLine(!file.empty() && line > 0 && tab->path == file ? std::size_t(line - 1)
                                                                                         : std::size_t(-1));
    // Breakpoints drawn hollow while a session runs
    showBreakpoints();
}

void Workbench::startTests(const std::vector<std::string>& names)
{
    if (!hasProject())
        return;
    saveQuietly();
    if (!cmake_->active() && javaBuild_.kind != JavaBuildKind::None) {
        runJavaTests(names);
        return;
    }
    if (tests_->run(names))
        tools_->show("tests", false);
    else if (cmake_->state() == CMakeProjects::State::Untrusted)
        tools_->show("cmake", false);
}

void Workbench::openProblem(const BuildProblem& problem)
{
    if (problem.file.empty())
        return;
    // After the click is done with, as for the Problems window
    app_.post([this, problem, alive = std::weak_ptr<char>(alive_)] {
        if (!alive.expired())
            goTo(problem.file, {std::max(problem.line - 1, 0), std::max(problem.column - 1, 0)}, true);
    });
}

void Workbench::editRunConfigurations()
{
    if (!hasProject() || runs_->configurations().empty())
        return;
    // A working copy; Save puts it back
    struct Form {
        std::vector<RunConfiguration> configs;
        std::size_t index = 0;
        tmui::Dropdown which, target;
        tmui::TextField name, arguments, workingDir, environment;
        tmui::Checkbox buildFirst;
        Rml::Element* fields = nullptr;
    };
    auto form = std::make_shared<Form>();
    form->configs = runs_->configurations();
    if (const RunConfiguration* chosen = runs_->selected())
        for (std::size_t i = 0; i < form->configs.size(); ++i)
            if (form->configs[i].name == chosen->name)
                form->index = i;

    tmui::Dialog dialog = tmui::Dialog::open(app_.context(), {.title = "Run Configurations",
                                                              .description = "What Run starts. Kept with the project's "
                                                                             "session in CodeMan's data folder.",
                                                              .maxWidth = 560.f,
                                                              .dismissOnOutsideClick = false});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    Rml::Element* top = addDiv(content, "cm-run-config-top");
    form->fields = addDiv(content, "cm-run-config-fields");

    std::vector<tmui::Option> executables;
    for (const CMakeTarget& t : cmake_->model().targets)
        if (t.type == "EXECUTABLE")
            executables.push_back({.value = t.name, .label = t.name});

    // Reads the fields into the configuration being edited
    auto read = [form] {
        if (form->index >= form->configs.size() || !form->name)
            return;
        RunConfiguration& c = form->configs[form->index];
        RunConfiguration before = c;
        c.name = form->name.value();
        c.target = form->target.value();
        c.arguments = form->arguments.value();
        c.workingDir = form->workingDir.value();
        c.environment = form->environment.value();
        c.buildFirst = form->buildFirst.checked();
        if (!(c == before))
            c.generated = false; // edited: the user's now
    };
    auto names = [form] {
        std::vector<tmui::Option> options;
        for (const RunConfiguration& c : form->configs)
            options.push_back({.value = c.name, .label = c.name});
        return options;
    };
    // Shows the configuration being edited
    auto fill = std::make_shared<std::function<void()>>();
    *fill = [form, executables, names] {
        while (form->fields->GetNumChildren() > 0)
            form->fields->RemoveChild(form->fields->GetChild(0));
        const RunConfiguration& c = form->configs[form->index];
        form->name = tmui::TextField(form->fields, {.label = "Name", .value = c.name});
        std::vector<tmui::Option> targets = executables;
        if (std::none_of(targets.begin(), targets.end(), [&](const tmui::Option& o) { return o.value == c.target; }))
            targets.push_back({.value = c.target, .label = c.target + " (not in the project)"});
        form->target = tmui::Dropdown(form->fields, targets, c.target, {.label = "Target"});
        form->arguments = tmui::TextField(form->fields, {.label = "Program arguments",
                                                         .supportingText = "As a shell splits them: quotes group words",
                                                         .value = c.arguments});
        form->workingDir = tmui::TextField(form->fields, {.label = "Working directory",
                                                          .placeholder = "The executable's folder",
                                                          .supportingText = "A relative folder is relative to the project",
                                                          .value = c.workingDir});
        form->environment = tmui::TextField(form->fields, {.label = "Environment variables",
                                                           .placeholder = "NAME=value",
                                                           .supportingText = "One per line, or separated by ;",
                                                           .value = c.environment,
                                                           .lines = 3});
        form->buildFirst = tmui::Checkbox(form->fields, "Build before running", c.buildFirst);
        form->which.setOptions(names());
        form->which.setValue(c.name);
    };
    form->which = tmui::Dropdown(top, names(), form->configs[form->index].name, {.label = "Configuration"});
    form->which.onSelect([form, read, fill](const std::string& value) {
        read();
        for (std::size_t i = 0; i < form->configs.size(); ++i)
            if (form->configs[i].name == value)
                form->index = i;
        (*fill)();
    });
    (*fill)();

    dialog.addAction("Duplicate", {.variant = tmui::Variant::Ghost}, [form, read, fill] {
        read();
        RunConfiguration copy = form->configs[form->index];
        copy.generated = false;
        const std::string base = copy.name;
        for (int n = 2; std::any_of(form->configs.begin(), form->configs.end(),
                                    [&](const RunConfiguration& c) { return c.name == copy.name; });
             ++n)
            copy.name = base + " (" + std::to_string(n) + ")";
        form->configs.push_back(std::move(copy));
        form->index = form->configs.size() - 1;
        (*fill)();
    });
    dialog.addAction("Remove", {.variant = tmui::Variant::Ghost}, [form, fill] {
        if (form->configs.size() <= 1)
            return;
        form->configs.erase(form->configs.begin() + std::ptrdiff_t(form->index));
        form->index = std::min(form->index, form->configs.size() - 1);
        (*fill)();
    });
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction("Save", {.variant = tmui::Variant::Primary}, [this, form, read, dialog]() mutable {
        read();
        // Names are how configurations are chosen: no blanks, no repeats
        std::set<std::string> seen;
        for (const RunConfiguration& c : form->configs)
            if (c.name.empty() || !seen.insert(c.name).second) {
                form->name.setError(c.name.empty() ? "Give it a name" : "Another configuration has this name");
                return;
            }
        const std::string chosen = form->configs[form->index].name;
        dialog.close();
        runs_->setConfigurations(form->configs);
        runs_->select(chosen);
        saveSessionNow();
    });
}

void Workbench::showCMakeProfiles()
{
    std::vector<std::string> views;
    if (cmake_->kind() == CMakeProjects::Kind::Makefile)
        views.push_back("Makefile");
    else
        for (const CMakeProfile& p : cmake_->profiles())
            views.push_back("CMake: " + p.displayName);
    tools_->setViews("cmake", std::move(views));
}

void Workbench::onDiskChange(const std::set<fs::path>& changed)
{
    if (!hasProject())
        return;
    cmake_->foldersChanged(changed);
    std::set<fs::path> folders;
    bool projectSettings = false;
    bool vcs = false;
    for (const fs::path& path : changed) {
        // A file of the project's, or git's own (a commit, a checkout, staging from a terminal)
        const fs::path inRepo = vcs_->repository().empty() ? fs::path() : path.lexically_relative(vcs_->repository());
        if (!inRepo.empty() && *inRepo.begin() == ".git")
            vcs = true;
        else if (!isExcluded(path))
            vcs = true;
        if (path.lexically_relative(root_).generic_string().rfind(".codeman", 0) == 0)
            projectSettings = true;
        if (!isExcluded(path))
            folders.insert(path);
    }
    if (projectSettings)
        settings_.reload();
    if (vcs)
        vcsChanged();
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
            if (generation == generation_) {
                // Files made or removed outside the editor (a build, git, a terminal): servers that watch them hear
                const std::vector<std::string>& before = index_.files();
                if (!before.empty()) {
                    std::vector<std::string> now = files, old = before;
                    std::sort(now.begin(), now.end());
                    std::sort(old.begin(), old.end());
                    std::vector<std::pair<fs::path, LspClient::FileChange>> changes;
                    std::vector<std::string> diff;
                    std::set_difference(now.begin(), now.end(), old.begin(), old.end(), std::back_inserter(diff));
                    for (const std::string& f : diff)
                        changes.emplace_back(root_ / fs::path(f), LspClient::FileChange::Created);
                    diff.clear();
                    std::set_difference(old.begin(), old.end(), now.begin(), now.end(), std::back_inserter(diff));
                    for (const std::string& f : diff)
                        changes.emplace_back(root_ / fs::path(f), LspClient::FileChange::Deleted);
                    servers_->filesChanged(changes);
                }
                index_.setFiles(std::move(files));
                buildSymbols();
            }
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
    quick_.open("Search Everywhere", "Files, classes, symbols and actions", [this](const std::string& q) {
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
        if (hasProject() && !q.empty()) {
            // Classes, then other symbols, a few of each
            std::vector<QuickItem> classes = symbolItems(q, true, 6, false);
            std::set<std::string> shown;
            for (QuickItem& item : classes) {
                shown.insert(item.detail);
                items.push_back(std::move(item));
            }
            std::size_t symbols = 0;
            for (QuickItem& item : symbolItems(q, false, 12, false))
                if (!shown.count(item.detail) && symbols++ < 6)
                    items.push_back(std::move(item));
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

// --- Symbols and recent locations ---

void Workbench::buildSymbols()
{
    if (!hasProject())
        return;
    if (symbolsBuilding_) {
        rebuildSymbols_ = true;
        return;
    }
    if (symbolThread_.joinable())
        symbolThread_.join();
    symbolsBuilding_ = true;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    symbolCancel_ = cancel;
    symbolThread_ = std::thread([this, root = root_, files = index_.files(), previous = symbols_.files(), generation = generation_,
                                 alive = std::weak_ptr<char>(alive_), cancel] {
        // One parser per language, made when first needed
        std::map<std::string, std::unique_ptr<Syntax>> syntaxes;
        auto syntaxFor = [&](const fs::path& path) -> Syntax* {
            const LanguageDef* def = packRegistry().forFile(path);
            if (!def || !def->spec.language || def->spec.outlineQuery.empty())
                return nullptr;
            auto [it, added] = syntaxes.try_emplace(def->id);
            if (added)
                it->second = Syntax::create(def->spec);
            return it->second.get();
        };
        auto built = SymbolIndex::build(root, files, previous, syntaxFor, [cancel] { return cancel->load(); });
        app_.post([this, built = std::move(built), generation, alive, cancel]() mutable {
            if (alive.expired())
                return;
            symbolsBuilding_ = false;
            if (generation == generation_ && !cancel->load()) {
                symbols_.set(std::move(built));
                refreshKotlinMains();
                if (quick_.isOpen() && (quick_.title() == "Go to Class" || quick_.title() == "Go to Symbol" ||
                                        quick_.title() == "Search Everywhere"))
                    quick_.refresh();
            }
            if (rebuildSymbols_ && generation == generation_) {
                rebuildSymbols_ = false;
                buildSymbols();
            }
        });
    });
}

namespace {

/** LSP's SymbolKind as the outline's kind names */
std::string lspKindName(int kind)
{
    switch (kind) {
    case 2: return "module";
    case 3: return "namespace";
    case 5: return "class";
    case 6: return "method";
    case 7: return "property";
    case 8: return "field";
    case 9: return "constructor";
    case 10: return "enum";
    case 11: return "interface";
    case 12: return "function";
    case 13: return "variable";
    case 14: return "constant";
    case 22: return "enummember";
    case 23: return "struct";
    case 26: return "type";
    default: return "symbol";
    }
}

/** The name part of a query ("draw" of "Widget::draw") */
std::string symbolName(const std::string& query)
{
    std::string name = query;
    for (const char* separator : {"::", "."}) {
        const std::size_t at = name.rfind(separator);
        if (at != std::string::npos) {
            name = name.substr(at + std::char_traits<char>::length(separator));
            break;
        }
    }
    name.erase(0, name.find_first_not_of(' '));
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    return name;
}

} // namespace

void Workbench::askServersForSymbols(const std::string& query)
{
    if (query == lspQuery_)
        return;
    for (const auto& [server, id] : lspRequests_)
        if (LspClient* client = servers_->clientById(server))
            client->cancel(id);
    lspRequests_.clear();
    lspQuery_ = query;
    lspSymbols_.clear();
    const std::string name = symbolName(query);
    if (name.empty())
        return;
    const std::weak_ptr<char> alive = alive_;
    for (const LanguageServers::Status& status : servers_->statuses()) {
        LspClient* client = servers_->clientById(status.id);
        if (!client || !client->ready() || !client->supports("workspaceSymbolProvider"))
            continue;
        const int id = client->request("workspace/symbol", {{"query", name}}, [this, alive, query](const nlohmann::json& result) {
            std::vector<ServerSymbol> found;
            if (result.is_array())
                for (const nlohmann::json& item : result) {
                    if (!item.is_object() || !item.contains("location"))
                        continue;
                    const nlohmann::json& location = item["location"];
                    ServerSymbol symbol;
                    symbol.name = item.value("name", std::string());
                    symbol.kind = lspKindName(item.value("kind", 0));
                    symbol.container = item.value("containerName", std::string());
                    symbol.path = fs::path(LspClient::uriPath(location.value("uri", std::string()))).lexically_normal();
                    if (location.contains("range"))
                        symbol.line = location["range"]["start"].value("line", std::size_t(0));
                    if (!symbol.name.empty() && !symbol.path.empty())
                        found.push_back(std::move(symbol));
                }
            app_.post([this, alive, query, found = std::move(found)]() mutable {
                if (alive.expired() || query != lspQuery_)
                    return;
                for (ServerSymbol& s : found)
                    lspSymbols_.push_back(std::move(s));
                if (quick_.isOpen() && quick_.query() == query)
                    quick_.refresh();
            });
        });
        lspRequests_.emplace_back(status.id, id);
    }
}

std::vector<QuickItem> Workbench::symbolItems(const std::string& query, bool classes, std::size_t count, bool withServers)
{
    struct Scored {
        int score;
        QuickItem item;
    };
    std::vector<Scored> scored;
    std::set<std::string> seen; // file:line, so a server's answer for a symbol the index has isn't listed twice
    const std::string section = classes ? "Classes" : "Symbols";
    auto add = [&](const std::string& name, const std::string& kind, const std::string& container, const std::string& file,
                   std::size_t line, int score, std::vector<int> positions) {
        if (!seen.insert(file + ":" + std::to_string(line)).second)
            return;
        QuickItem item;
        item.section = section;
        item.text = name;
        item.positions = std::move(positions);
        item.detail = kind + "  ·  " + (container.empty() ? "" : container + "  ·  ") + file + ":" + std::to_string(line + 1);
        item.run = [this, path = root_ / fs::path(file), line, name] { openAtLine(path, line, name); };
        scored.push_back({score, std::move(item)});
    };
    for (SymbolIndex::Match& m : symbols_.search(query, classes, count))
        add(m.symbol->name, m.symbol->kind, m.symbol->container, m.symbol->file, m.symbol->line, m.score, std::move(m.positions));
    if (withServers) {
        askServersForSymbols(query);
        const std::string name = symbolName(query);
        // "Outer::name": the server was asked for the name; its container has to match too
        std::string outer = query.substr(0, std::min(query.rfind("::"), query.rfind('.')));
        if (outer.size() == query.size())
            outer.clear();
        for (const ServerSymbol& s : lspSymbols_) {
            if (classes && !isClassKind(s.kind))
                continue;
            // Only the project's own: a server knows the system's headers too
            const fs::path relative = s.path.lexically_relative(root_);
            if (relative.empty() || *relative.begin() == "..")
                continue;
            FuzzyMatch match = fuzzyMatch(name, s.name);
            if (!match.matched || (!outer.empty() && !fuzzyMatch(outer, s.container).matched))
                continue;
            int score = match.score - int(std::min<std::size_t>(s.name.size(), 200));
            if (s.name.size() == name.size())
                score += 100000;
            add(s.name, s.kind, s.container, relative.generic_string(), s.line, score, std::move(match.positions));
        }
    }
    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.score > b.score; });
    std::vector<QuickItem> items;
    for (std::size_t i = 0; i < scored.size() && i < count; ++i)
        items.push_back(std::move(scored[i].item));
    return items;
}

void Workbench::gotoSymbol(bool classes, std::string query)
{
    const char* title = classes ? "Go to Class" : "Go to Symbol";
    const char* placeholder = symbolsBuilding_ && symbols_.size() == 0 ? "Indexing symbols…"
                              : classes                                 ? "Class name (Outer::Name works too)"
                                                                        : "Symbol name (Class::member works too)";
    quick_.open(title, placeholder, [this, classes](const std::string& q) { return symbolItems(q, classes, 60, true); },
                std::move(query));
}

void Workbench::openAtLine(const fs::path& path, std::size_t line, const std::string& name)
{
    if (EditorTab* from = editors_->active()) {
        navigationBack_.push_back({from->path, from->editor->caret()});
        if (navigationBack_.size() > 100)
            navigationBack_.erase(navigationBack_.begin());
        navigationForward_.clear();
    }
    EditorTab* tab = editors_->open(path);
    if (!tab)
        return;
    const TextBuffer& buffer = tab->editor->buffer();
    line = std::min(line, buffer.lineCount() == 0 ? 0 : buffer.lineCount() - 1);
    std::size_t offset = buffer.lineStart(line);
    // The name's last part ("draw" of "Widget::draw"), as a whole word in the line
    const std::string text = buffer.lineText(line);
    std::string word = name;
    if (const std::size_t at = word.rfind("::"); at != std::string::npos)
        word = word.substr(at + 2);
    auto isWord = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (std::size_t at = word.empty() ? std::string::npos : text.find(word); at != std::string::npos; at = text.find(word, at + 1))
        if ((at == 0 || !isWord(text[at - 1])) && (at + word.size() >= text.size() || !isWord(text[at + word.size()]))) {
            offset += at;
            break;
        }
    tab->editor->select(offset, offset);
    tab->editor->revealCaret(true);
    tab->editor->focusEditor();
}

void Workbench::recordLocation(const fs::path& path, std::size_t line, bool changed)
{
    if (path.empty())
        return;
    // Nearby lines are the same place: it moves to the front, and stays changed once changed
    for (auto it = recentLocations_.begin(); it != recentLocations_.end(); ++it)
        if (it->path == path && (it->line > line ? it->line - line : line - it->line) <= 3) {
            changed = changed || it->changed;
            recentLocations_.erase(it);
            break;
        }
    recentLocations_.insert(recentLocations_.begin(), {path, line, changed});
    if (recentLocations_.size() > 60)
        recentLocations_.pop_back();
}

void Workbench::trackLocation()
{
    EditorTab* tab = editors_->active();
    const fs::path path = tab ? tab->path : fs::path();
    const std::size_t line = tab ? tab->editor->buffer().lineOf(tab->editor->caret()) : 0;
    // Leaving a file, or jumping far within one, makes the place left a recent location
    const bool jumped = path == lastPlace_ && (line > lastPlaceLine_ ? line - lastPlaceLine_ : lastPlaceLine_ - line) > 10;
    if (!lastPlace_.empty() && (path != lastPlace_ || jumped) && editors_->find(lastPlace_))
        recordLocation(lastPlace_, lastPlaceLine_, false);
    lastPlace_ = path;
    lastPlaceLine_ = line;
}

void Workbench::recentLocations(bool changedOnly)
{
    // The place here counts too, so it's not offered as somewhere to go
    if (EditorTab* tab = editors_->active())
        recordLocation(tab->path, tab->editor->buffer().lineOf(tab->editor->caret()), false);
    struct Place {
        RecentLocation location;
        std::string code;
    };
    // Each place's line, from its editor or the file
    std::vector<Place> places;
    std::map<fs::path, std::vector<std::string>> files;
    std::set<std::pair<fs::path, std::size_t>> seen = {{recentLocations_.empty() ? fs::path() : recentLocations_[0].path,
                                                        recentLocations_.empty() ? 0 : recentLocations_[0].line}};
    for (std::size_t i = 1; i < recentLocations_.size(); ++i) {
        const RecentLocation& l = recentLocations_[i];
        // Edits can bring two places to one line
        if ((changedOnly && !l.changed) || !seen.insert({l.path, l.line}).second)
            continue;
        std::string code;
        if (EditorTab* tab = editors_->find(l.path)) {
            if (l.line >= tab->editor->buffer().lineCount())
                continue;
            code = tab->editor->buffer().lineText(l.line);
        } else {
            auto [it, added] = files.try_emplace(l.path);
            if (added) {
                std::error_code ec;
                if (fs::file_size(l.path, ec) < (8u << 20) && !ec) {
                    std::ifstream in(l.path, std::ios::binary);
                    for (std::string text; std::getline(in, text);) {
                        if (!text.empty() && text.back() == '\r')
                            text.pop_back();
                        it->second.push_back(std::move(text));
                    }
                }
            }
            if (l.line >= it->second.size())
                continue;
            code = it->second[l.line];
        }
        code.erase(0, code.find_first_not_of(" \t"));
        while (!code.empty() && (code.back() == ' ' || code.back() == '\t'))
            code.pop_back();
        if (code.size() > 120)
            code = code.substr(0, 117) + "…";
        places.push_back({l, code.empty() ? std::string("(empty line)") : code});
    }
    const std::string title = changedOnly ? "Recent Changed Locations" : "Recent Locations";
    quick_.open(title, "File name or code; " + keymap_.shortcutText("navigate.recentLocations") + " again: " +
                           (changedOnly ? "every place" : "changed only"),
                [this, places](const std::string& q) {
                    std::vector<QuickItem> items;
                    for (const Place& p : places) {
                        const std::string where = relative(p.location.path) + ":" + std::to_string(p.location.line + 1);
                        if (!q.empty() && !fuzzyMatch(q, p.code).matched && !fuzzyMatch(q, where).matched)
                            continue;
                        QuickItem item;
                        item.text = p.code;
                        item.code = true;
                        if (!q.empty())
                            item.positions = fuzzyMatch(q, p.code).positions;
                        item.detail = where + (p.location.changed ? "  ·  changed" : "");
                        item.run = [this, path = p.location.path, line = p.location.line] { openAtLine(path, line, {}); };
                        items.push_back(std::move(item));
                    }
                    return items;
                });
}

// --- Java ---

void Workbench::trustProject()
{
    if (!hasProject() || projectTrusted_)
        return;
    projectTrusted_ = true;
    servers_->setTrusted(true);
    if (cmake_->active() && !cmake_->trusted())
        cmake_->trust();
    saveSessionNow();
    reloadJavaBuild();
    status("Trusted: CodeMan runs this project's builds now");
}

const Jdk* Workbench::projectJdk() const { return pickJdk(jdks_, projectJdk_); }

void Workbench::setProjectJdk(const fs::path& home)
{
    projectJdk_ = home;
    saveSessionNow();
    const Jdk* jdk = projectJdk();
    status(jdk ? "The project's JDK: " + jdk->name() : "No JDK for the project");
}

void Workbench::chooseJdk()
{
    jdks_ = findAllJdks(); // one installed since shows up
    const Jdk* current = projectJdk();
    quick_.open("Project JDK", "JDK name or version", [this, current](const std::string& q) {
        std::vector<QuickItem> items;
        for (const Jdk& jdk : jdks_) {
            FuzzyMatch match = fuzzyMatch(q, jdk.name());
            if (!match.matched && !fuzzyMatch(q, jdk.home.string()).matched)
                continue;
            QuickItem item;
            item.section = "JDKs";
            item.text = jdk.name();
            item.positions = std::move(match.positions);
            std::string detail = jdk.compiler ? "JDK" : "runtime only (no javac)";
            if (current && jdk.home == current->home)
                detail = (projectJdk_.empty() ? "picked" : "chosen") + std::string("  ·  ") + detail;
            detail += "  ·  " + jdk.source + "  ·  " + jdk.home.string();
            item.detail = detail;
            item.run = [this, home = jdk.home] { setProjectJdk(home); };
            items.push_back(std::move(item));
        }
        if (!projectJdk_.empty() && q.empty()) {
            QuickItem automatic{.section = "Choice", .text = "Let CodeMan Pick", .detail = "JAVA_HOME's, else the newest JDK"};
            automatic.run = [this] { setProjectJdk({}); };
            items.push_back(std::move(automatic));
        }
        if (jdks_.empty())
            items.push_back({.section = "JDKs", .text = "No JDKs found", .detail = "Download one, or install one", .enabled = false});
        if (downloadingJdk()) {
            QuickItem cancel{.section = "Download", .text = "Cancel the Download", .detail = jdkProgress_};
            cancel.run = [this] { cancelJdkDownload(); };
            items.push_back(std::move(cancel));
        } else if (fuzzyMatch(q, "Download a JDK").matched) {
            QuickItem download{.section = "Download", .text = "Download a JDK…",
                               .detail = "Temurin, Zulu, SapMachine, GraalVM, …: any version, for this project"};
            download.run = [this] { chooseJdkDistribution(); };
            items.push_back(std::move(download));
        }
        return items;
    });
}

// --- Running and debugging Java, through java-debug in JDT LS ---

void Workbench::javaCommand(const std::string& command, nlohmann::json arguments,
                            std::function<void(const nlohmann::json&, const std::string&)> done)
{
    LspClient* client = servers_->clientById("jdtls");
    if (!client) {
        done({}, projectTrusted_ ? "JDT LS isn't running: open a Java file, or download it from the status bar"
                                 : "Java programs run once JDT LS has the whole project: trust it first (File > Trust Project)");
        return;
    }
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive, done](nlohmann::json result, std::string why) {
        app_.post([alive, done, result = std::move(result), why = std::move(why)] {
            if (!alive.expired())
                done(result, why);
        });
    };
    client->request(
        "workspace/executeCommand", {{"command", command}, {"arguments", std::move(arguments)}},
        [post](const nlohmann::json& result) { post(result, {}); },
        [post, this](const nlohmann::json& error) {
            std::string why = error.is_object() ? error.value("message", std::string()) : std::string("no answer");
            // A command no plugin handles: java-debug isn't loaded (or the syntax server is running)
            if (why.find("No delegateCommandHandler") != std::string::npos || why.find("not supported") != std::string::npos)
                why = !projectTrusted_ ? "Java programs run once JDT LS has the whole project: trust it first (File > Trust Project)"
                                       : "java-debug isn't loaded into JDT LS. Download JDT LS again from the status bar (java-debug "
                                         "comes with it), or set lsp.jdtls.bundles to its jar";
            post({}, why);
        });
}

void Workbench::refreshJavaMains()
{
    if (!servers_->clientById("jdtls") || !projectTrusted_)
        return;
    javaCommand("vscode.java.resolveMainClass", nlohmann::json::array(), [this](const nlohmann::json& result, const std::string& why) {
        if (!why.empty() || !result.is_array())
            return;
        std::vector<JavaMainClass> mains;
        for (const nlohmann::json& m : result)
            if (m.is_object() && m.value("mainClass", std::string()).size() > 0)
                mains.push_back({m.value("mainClass", std::string()), m.value("projectName", std::string()),
                                 fs::path(m.value("filePath", std::string()))});
        runs_->setJavaMains(mains);
    });
}

void Workbench::refreshKotlinMains()
{
    hasKotlin_ = hasProject() && hasKotlinSources(index_.files());
    std::vector<JavaMainClass> mains;
    std::set<std::string> seen;
    for (const auto& [file, entry] : symbols_.files()) {
        if (!file.ends_with(".kt"))
            continue;
        // A top-level function named main; the file says which class it's in, and whether it's a real main
        const bool candidate = std::any_of(entry.symbols.begin(), entry.symbols.end(), [](const Symbol& s) {
            return s.name == "main" && s.kind == "function" && s.container.empty();
        });
        if (!candidate)
            continue;
        std::ifstream in(root_ / fs::path(file), std::ios::binary);
        const std::string text(std::istreambuf_iterator<char>(in), {});
        const std::string mainClass = kotlinMainClass(text, fs::path(file));
        if (!mainClass.empty() && seen.insert(mainClass).second)
            mains.push_back({mainClass, {}, root_ / fs::path(file)});
    }
    runs_->setJavaMains(mains, "kotlin");
}

void Workbench::kotlinCommand(const std::string& command, nlohmann::json arguments,
                              std::function<void(const nlohmann::json&, const std::string&)> done)
{
    if (!projectTrusted_) {
        done({}, "Kotlin programs run through kotlin-lsp, which reads the project with its Gradle build: trust it first "
                 "(File > Trust Project)");
        return;
    }
    LspClient* client = servers_->clientById("kotlin-lsp");
    bool busy = false;
    for (const LanguageServers::Status& s : servers_->statuses())
        if (s.id == "kotlin-lsp")
            busy = !s.progress.empty();
    if (!client || busy) {
        // Started without a Kotlin file open, or still reading the build: this waits for it
        if (!client && !servers_->ensureFor("kotlin")) {
            done({}, "kotlin-lsp is turned off (lsp.kotlin-lsp.enabled)");
            return;
        }
        kotlinWaiting_.push_back({[this, command, arguments, done] { kotlinCommand(command, arguments, done); },
                                  [done](const std::string& why) { done({}, why); }});
        kotlinStatusChanged();
        return;
    }
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive, done](nlohmann::json result, std::string why) {
        app_.post([alive, done, result = std::move(result), why = std::move(why)] {
            if (!alive.expired())
                done(result, why);
        });
    };
    client->request(
        "workspace/executeCommand", {{"command", command}, {"arguments", std::move(arguments)}},
        [post](const nlohmann::json& result) { post(result, {}); },
        [post](const nlohmann::json& error) {
            post({}, error.is_object() ? error.value("message", std::string("no answer")) : std::string("no answer"));
        });
}

void Workbench::kotlinStatusChanged()
{
    if (kotlinWaiting_.empty())
        return;
    const LanguageServers::Status* status = nullptr;
    const std::vector<LanguageServers::Status> statuses = servers_->statuses();
    for (const LanguageServers::Status& s : statuses)
        if (s.id == "kotlin-lsp")
            status = &s;
    std::string why;
    if (!status)
        why = "kotlin-lsp isn't running";
    else if (status->state == LanguageServers::State::Missing)
        why = "kotlin-lsp isn't installed: click it in the status bar to download it, or set lsp.kotlin-lsp.path";
    else if (status->state == LanguageServers::State::Crashed || status->state == LanguageServers::State::Stopped)
        why = "kotlin-lsp stopped" + (status->detail.empty() ? std::string() : ": " + status->detail);
    else if (status->state != LanguageServers::State::Ready || !status->progress.empty())
        return; // starting, downloading, or reading the build: wait
    std::vector<KotlinWaiting> waiting;
    waiting.swap(kotlinWaiting_);
    for (KotlinWaiting& w : waiting)
        why.empty() ? w.retry() : w.fail(why);
}

void Workbench::prepareKotlinLaunch(const RunConfiguration& config, bool debug,
                                    std::function<void(int, nlohmann::json, std::string)> done)
{
    const RunConfiguration copy = config;
    // A debug server for the project's folder: kotlin-lsp builds the main class's module, runs it and debugs it
    kotlinCommand("start_debug_server", {LspClient::fileUri(root_.string())},
                  [this, copy, debug, done](const nlohmann::json& result, const std::string& why) {
        int port = 0;
        if (result.is_number_integer())
            port = result.get<int>();
        else if (result.is_object() && result.value("port", 0) > 0)
            port = result.value("port", 0);
        if (!why.empty() || port <= 0)
            return done(0, {}, why.empty() ? "kotlin-lsp gave no debugger port" : why);
        fs::path dir = copy.workingDir.empty() ? root_ : fs::path(copy.workingDir);
        if (dir.is_relative())
            dir = root_ / dir;
        nlohmann::json env = nlohmann::json::object();
        for (const auto& [name, value] : parseEnvironment(copy.environment))
            env[name] = value;
        // tool "java": built with the project's build, run as java (as the VS Code extension's intellij_jvm launches
        // are); without it, kotlin-lsp may run it through Gradle, whose program output comes after the session ends
        nlohmann::json launch = {{"type", "intellij_jvm"},
                                 {"tool", "java"},
                                 {"name", copy.name},
                                 {"request", "launch"},
                                 {"mainClass", copy.mainClass},
                                 {"args", splitArguments(copy.arguments)},
                                 {"cwd", dir.lexically_normal().string()},
                                 {"env", env},
                                 {"console", "internalConsole"},
                                 {"noDebug", !debug}};
        done(port, std::move(launch), {});
    });
}

fs::path Workbench::kotlinClassesScript()
{
    // Only in CodeMan's own data folder: Gradle runs it, so it can't be anywhere another user could write first (not
    // the shared temporary folder). JDT LS splits the Gradle arguments at spaces, so a path with one can't be given
    const fs::path script = dataDir_ / "gradle" / "codeman-kotlin-classes.gradle";
    if (script.string().find(' ') != std::string::npos)
        return {};
    const std::string_view text = gradleKotlinClassesScript();
    std::string have;
    {
        std::ifstream in(script, std::ios::binary);
        have.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Written again unless it's exactly what CodeMan would write
    if (have != text) {
        std::error_code ec;
        fs::create_directories(script.parent_path(), ec);
        std::ofstream out(script, std::ios::binary | std::ios::trunc);
        out.write(text.data(), std::streamsize(text.size()));
        if (!out)
            return {};
    }
    return script;
}

void Workbench::prepareJavaLaunch(const RunConfiguration& config, std::function<void(JavaLaunch, std::string)> done)
{
    const std::string mainClass = config.mainClass, project = config.javaProject;
    // Compile, as JDT LS does as files change; then where the classes are, then which java
    const nlohmann::json build = {nlohmann::json({{"mainClass", mainClass}, {"projectName", project}, {"isFullBuild", false}}).dump()};
    javaCommand("vscode.java.buildWorkspace", build, [this, done, mainClass, project](const nlohmann::json& status, const std::string& why) {
        if (!why.empty())
            return done({}, why);
        // BuildWorkspaceStatus: FAILED, SUCCEED, WITH_ERROR, CANCELLED, as a number or a name
        const int code = status.is_number() ? status.get<int>()
                         : status.is_string() ? (status == "SUCCEED" ? 1 : status == "WITH_ERROR" ? 2 : 0) : 1;
        if (code == 2)
            return done({}, "The project has compile errors, so " + mainClass + " didn't run. They're in Problems.");
        if (code != 1)
            return done({}, "JDT LS couldn't compile the project");
        javaCommand("vscode.java.resolveClasspath", {mainClass, project},
                    [this, done, mainClass, project](const nlohmann::json& paths, const std::string& why) {
            if (!why.empty())
                return done({}, why);
            JavaLaunch launch;
            if (paths.is_array() && paths.size() >= 2) {
                for (const nlohmann::json& p : paths[0])
                    if (p.is_string())
                        launch.modulePaths.push_back(p.get<std::string>());
                for (const nlohmann::json& p : paths[1])
                    if (p.is_string())
                        launch.classPaths.push_back(p.get<std::string>());
            }
            javaCommand("vscode.java.resolveJavaExecutable", {mainClass, project},
                        [this, done, launch](const nlohmann::json& java, const std::string&) mutable {
                // The project's JVM as JDT LS knows it; else the project's JDK
                launch.java = java.is_string() ? java.get<std::string>() : std::string();
                if (launch.java.empty())
                    if (const Jdk* jdk = projectJdk())
                        launch.java = jdk->java().string();
                if (launch.java.empty())
                    return done({}, "There's no java to run it with. File > Project JDK… lists what's found.");
                done(std::move(launch), {});
            });
        });
    });
}

void Workbench::startJavaDebug(const RunConfiguration& config)
{
    const RunConfiguration copy = config;
    tools_->show("debug", false);
    if (throughKotlin(copy)) {
        message("Building " + copy.mainClass + " through kotlin-lsp to debug it…");
        prepareKotlinLaunch(copy, true, [this, copy](int port, nlohmann::json launch, std::string why) {
            if (!why.empty()) {
                message("Couldn't debug " + copy.name + ": " + why);
                return;
            }
            if (debugs_->debugJava(copy, root_, port, std::move(launch), "intellij_jvm", "kotlin-lsp"))
                tools_->show("debug", false);
        });
        return;
    }
    prepareJavaLaunch(copy, [this, copy](JavaLaunch launch, std::string why) {
        if (!why.empty()) {
            message("Couldn't debug " + copy.name + ": " + why);
            return;
        }
        javaCommand("vscode.java.startDebugSession", nlohmann::json::array(), [this, copy, launch](const nlohmann::json& port, const std::string& why) {
            if (!why.empty() || !port.is_number_integer()) {
                message("Couldn't debug " + copy.name + ": " + (why.empty() ? "java-debug gave no port" : why));
                return;
            }
            fs::path dir = copy.workingDir.empty() ? root_ : fs::path(copy.workingDir);
            if (dir.is_relative())
                dir = root_ / dir;
            nlohmann::json env = nlohmann::json::object();
            for (const auto& [name, value] : parseEnvironment(copy.environment))
                env[name] = value;
            const nlohmann::json request = {{"type", "java"},
                                            {"name", copy.name},
                                            {"request", "launch"},
                                            {"mainClass", copy.mainClass},
                                            {"projectName", copy.javaProject},
                                            {"args", copy.arguments},
                                            {"cwd", dir.lexically_normal().string()},
                                            {"env", env},
                                            {"classPaths", launch.classPaths},
                                            {"modulePaths", launch.modulePaths},
                                            {"javaExec", launch.java},
                                            {"console", "internalConsole"},
                                            {"stopOnEntry", false}};
            if (debugs_->debugJava(copy, root_, port.get<int>(), request))
                tools_->show("debug", false);
        });
    });
}

void Workbench::runJavaTests(const std::vector<std::string>& names)
{
    // Names are the Tests window's: "GreeterTest.greets()", with the class's full name kept as its label
    std::vector<std::string> goals = {"test"};
    const bool maven = javaBuild_.kind == JavaBuildKind::Maven;
    std::string mavenFilter;
    for (const std::string& name : names) {
        const Tests::Item* item = tests_->find(name);
        const std::size_t dot = name.find('.');
        if (!item || item->info.labels.empty() || dot == std::string::npos)
            continue;
        JUnitCase test;
        test.className = item->info.labels.front();
        test.name = name.substr(dot + 1);
        if (maven)
            mavenFilter += (mavenFilter.empty() ? "" : ",") + javaTestFilter(test, true);
        else
            goals.insert(goals.end(), {"--tests", javaTestFilter(test, false)});
    }
    if (!mavenFilter.empty())
        goals.insert(goals.end(), {"-Dtest=" + mavenFilter, "-Dsurefire.failIfNoSpecifiedTests=false"});
    javaTestsSince_ = fs::file_time_type::clock::now() - std::chrono::seconds(1);
    javaTestsPending_ = runJavaGoals(goals);
}

void Workbench::readJavaTestResults()
{
    std::vector<Tests::Item> items;
    for (const fs::path& report : findJUnitReports(root_, javaTestsSince_)) {
        std::ifstream in(report, std::ios::binary);
        const std::string xml(std::istreambuf_iterator<char>(in), {});
        for (const JUnitCase& c : parseJUnitXml(xml)) {
            Tests::Item item;
            const std::size_t dot = c.className.rfind('.');
            const std::string simple = dot == std::string::npos ? c.className : c.className.substr(dot + 1);
            item.info.name = simple + "." + c.name;
            item.info.labels = {c.className};
            // Its class's file, for a double click
            for (const SymbolIndex::Match& m : symbols_.search(simple, true, 5))
                if (m.symbol->name == simple) {
                    item.info.file = root_ / fs::path(m.symbol->file);
                    break;
                }
            item.status = c.status == JUnitCase::Status::Passed   ? TestStatus::Passed
                          : c.status == JUnitCase::Status::Failed ? TestStatus::Failed
                                                                  : TestStatus::Skipped;
            item.detail = c.message;
            item.seconds = c.seconds;
            for (std::size_t pos = 0; pos < c.output.size();) {
                std::size_t end = c.output.find('\n', pos);
                if (end == std::string::npos)
                    end = c.output.size();
                item.output.push_back(c.output.substr(pos, end - pos));
                pos = end + 1;
            }
            items.push_back(std::move(item));
        }
    }
    if (items.empty()) {
        message("The test run wrote no JUnit reports. Its output is in the Build window.");
        return;
    }
    tests_->setResults(std::move(items));
    tools_->show("tests", false);
}

// --- Gradle and Maven ---

std::string Workbench::javaBuildProgram() const
{
    if (!javaBuild_.wrapper.empty())
        return javaBuild_.wrapper.string();
    // Only the user's own settings say what runs
    const bool gradle = javaBuild_.kind == JavaBuildKind::Gradle;
    const std::string chosen = settings_.getFromUser(gradle ? "gradle.path" : "maven.path", std::string());
    if (!chosen.empty())
        return findOnPath(chosen);
    if (std::string found = findOnPath(gradle ? "gradle" : "mvn"); !found.empty())
        return found;
    // Then the one CodeMan downloaded, or the full installer's
    const BuildToolDef* tool = packRegistry().buildTool(gradle ? "gradle" : "maven");
    return tool ? installedProgram(tool->id, tool->download) : std::string();
}

std::vector<std::pair<std::string, std::string>> Workbench::javaBuildEnvironment() const
{
    // The project's JDK if it's a full JDK new enough for what the build asks; else one that is
    const Jdk* jdk = projectJdk();
    if (!jdk || !jdk->compiler || (javaBuild_.javaRelease && jdk->feature < javaBuild_.javaRelease)) {
        if (const Jdk* other = pickJdk(jdks_, {}, javaBuild_.javaRelease); other && other->compiler)
            jdk = other;
    }
    if (!jdk)
        return {};
    return {{"JAVA_HOME", jdk->home.string()}};
}

void Workbench::reloadJavaBuild()
{
    taskRunner_->stop();
    tasksLoading_ = false;
    gradleTasks_.clear();
    tasksError_.clear();
    javaBuild_ = hasProject() ? detectJavaBuild(root_) : JavaBuild{};
    tools_->setTitle("javabuild", javaBuild_.kind == JavaBuildKind::Maven ? "Maven" : "Gradle");
    std::vector<std::string> views;
    if (!javaBuild_.modules.empty()) {
        views.push_back(javaBuild_.name());
        for (const JavaModule& m : javaBuild_.modules)
            views.push_back(m.name);
    }
    if (std::find(views.begin(), views.end(), javaModule_) == views.end())
        javaModule_.clear();
    tools_->setViews("javabuild", views);
    if (javaBuild_.kind == JavaBuildKind::Gradle && projectTrusted_)
        loadGradleTasks();
    renderJavaBuild();
    // A Gradle or Maven build needs a JDK to run (the one it asks for, or any), and Gradle or Maven if it has no wrapper
    if (javaBuild_.kind != JavaBuildKind::None) {
        needJdk(javaBuild_.javaRelease);
        needBuildTool();
    }
}

void Workbench::loadGradleTasks()
{
    const std::string program = javaBuildProgram();
    if (program.empty())
        return;
    taskOutput_.clear();
    tasksLoading_ = true;
    if (!taskRunner_->start({program, "tasks", "--all", "--console=plain"}, root_, javaBuildEnvironment())) {
        tasksLoading_ = false;
        tasksError_ = program + " didn't start";
    }
}

void Workbench::renderJavaBuild()
{
    if (!javaBuildView_)
        return;
    if (javaBuild_.kind == JavaBuildKind::None) {
        javaBuildView_->show({}, hasProject() ? "This project has no Gradle or Maven build." : "Open a project to see its build.");
        return;
    }
    const bool gradle = javaBuild_.kind == JavaBuildKind::Gradle;
    std::vector<JavaBuildView::Item> items;
    std::string note, action;
    if (gradle) {
        // The tasks of the module shown: "app:test" in app is "test"; the whole build's have no prefix
        const std::string prefix = javaModule_.empty() ? std::string() : javaModule_ + ":";
        for (const GradleTask& t : gradleTasks_) {
            if (prefix.empty() ? t.name.find(':') != std::string::npos : t.name.rfind(prefix, 0) != 0)
                continue;
            const std::string name = t.name.substr(prefix.size());
            if (name.find(':') != std::string::npos)
                continue; // a deeper module's
            items.push_back({name, t.description, t.group});
        }
        if (gradleTasks_.empty())
            for (const char* t : {"build", "assemble", "test", "check", "clean"})
                items.push_back({t, "", "Common Tasks"});
    } else {
        static const std::map<std::string, std::string> what = {
            {"clean", "Deletes the build's output"},  {"validate", "Checks the project is correct"},
            {"compile", "Compiles the sources"},      {"test", "Runs the tests"},
            {"package", "Makes the jar or war"},      {"verify", "Runs the integration checks"},
            {"install", "Puts it in the local repository"}};
        for (const std::string& phase : mavenPhases())
            items.push_back({phase, what.count(phase) ? what.at(phase) : "", "Lifecycle"});
    }
    if (!projectTrusted_) {
        note = "Running " + javaBuild_.name() + " runs this project's build scripts. Trust the project to " +
               (gradle ? "list its tasks and run them." : "run them.");
        action = "Trust Project";
    } else if (!buildToolProgress_.empty()) {
        note = buildToolProgress_ + "…";
        action = "Cancel";
    } else if (javaBuildProgram().empty()) {
        note = gradle ? "Gradle wasn't found: the project has no gradlew, and there's no gradle on PATH. Download it, or set gradle.path in your settings."
                      : "Maven wasn't found: the project has no mvnw, and there's no mvn on PATH. Download it, or set maven.path in your settings.";
        if (buildToolOffer().empty())
            note = note.substr(0, note.find(" Download it")) + " Set " + (gradle ? "gradle.path" : "maven.path") + " in your settings.";
        else
            action = "Download";
    } else if (tasksLoading_) {
        note = "Loading the tasks…";
    } else if (!tasksError_.empty()) {
        note = tasksError_;
        action = "Try Again";
    }
    javaBuildView_->show(std::move(items), note, action);
    showBuildTarget(); // the tasks are what its Run offers
}

bool Workbench::runJavaGoals(const std::vector<std::string>& goals, std::optional<std::string> module)
{
    const std::string inModule = module ? *module : javaModule_;
    if (javaBuild_.kind == JavaBuildKind::None || goals.empty())
        return false;
    if (!projectTrusted_) {
        message("Running " + javaBuild_.name() + " runs this project's build scripts. Trust the project first.",
                "Trust Project", [this] { trustProject(); });
        return false;
    }
    const std::string program = javaBuildProgram();
    if (program.empty()) {
        if (!buildToolProgress_.empty()) {
            message(buildToolProgress_ + ": the build runs once it's there.");
            return false;
        }
        const std::string offer = buildToolOffer();
        const std::string text = javaBuild_.name() + " wasn't found. Set " +
                                 (javaBuild_.kind == JavaBuildKind::Gradle ? "gradle.path" : "maven.path") + " in your settings" +
                                 (offer.empty() ? "." : ", or download " + offer + ".");
        if (offer.empty())
            message(text);
        else
            message(text, "Download", [this] { downloadBuildTool(); });
        return false;
    }
    saveQuietly(); // the build reads the files on disk
    std::string title = javaBuild_.name();
    for (const std::string& g : goals)
        title += " " + g;
    if (!inModule.empty())
        title += " (" + inModule + ")";
    const bool started = builds_->runCommand(title, javaBuildCommand(javaBuild_, program, goals, inModule), root_,
                                             javaBuildEnvironment());
    tools_->show("build", false);
    return started;
}

// --- Layout ---

void Workbench::setProjectVisible(bool visible)
{
    if (visible)
        tools_->show("project", false);
    else
        tools_->hide("project");
}

void Workbench::revealActive()
{
    EditorTab* tab = editors_->active();
    if (!tab)
        return;
    setProjectView("Project");
    setProjectVisible(true);
    if (project_->reveal(tab->path))
        project_->focus();
}

// --- Status ---

void Workbench::message(const std::string& text, const std::string& action, std::function<void()> onAction)
{
    if (action.empty())
        tmui::showSnackbar(app_.context(), text);
    else
        tmui::showSnackbar(app_.context(), text, {.actionLabel = action, .onAction = std::move(onAction)});
    status(text);
    // Kept in the Notifications window too
    const std::time_t now = std::time(nullptr);
    char time[16] = "";
    if (const std::tm* local = std::localtime(&now))
        std::strftime(time, sizeof time, "%H:%M", local);
    notes_.insert(notes_.begin(), {time, text});
    if (notes_.size() > 200)
        notes_.resize(200);
    renderNotifications();
    if (!tools_->visible("notifications"))
        tools_->setBadge("notifications", true);
}

void Workbench::status(const std::string& text) { statusText_ = text; }

void Workbench::updateToolAvailability()
{
    if (!hasProject())
        return;
    // Only the windows that apply to this project have buttons: no CMake window in a Gradle project, no Git
    // windows outside a repository. A program running or being debugged keeps its window
    const bool builds = cmake_->active() || javaBuild_.kind != JavaBuildKind::None;
    const bool git = !vcs_->repository().empty();
    tools_->setAvailable("cmake", cmake_->active());
    tools_->setAvailable("javabuild", javaBuild_.kind != JavaBuildKind::None);
    tools_->setAvailable("build", builds || builds_->busy());
    tools_->setAvailable("run", builds || runs_->busy());
    tools_->setAvailable("debug", builds || debugs_->busy() || debugs_->attached());
    tools_->setAvailable("tests", builds);
    tools_->setAvailable("commit", git);
    tools_->setAvailable("git", git);
}

void Workbench::afterFrame()
{
    updateToolAvailability();
    // Edits made this frame go to the language servers together
    servers_->flush();
    completion_->afterFrame();
    annotations_->afterFrame();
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
    serverStatusChanged_ = false;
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
        // A Java file: the JDK it's for
        const LanguageDef* def = packRegistry().forFile(tab->path);
        std::string jdk;
        if (def && (def->id == "java" || def->id == "kotlin")) {
            const Jdk* j = projectJdk();
            jdk = !jdkProgress_.empty() ? jdkProgress_
                  : !j                  ? "No JDK"
                                        : (j->compiler ? "JDK " : "JRE ") + (j->feature ? std::to_string(j->feature) : j->name());
        }
        show("status-jdk", jdk);
    } else {
        for (const char* id : {"status-caret", "status-readonly", "status-ending", "status-encoding", "status-indent", "status-language", "status-jdk"})
            show(id, "");
    }

    {
        const bool shown = vcs_->active() && vcs_->reads() > 0;
        Rml::Element* branch = document_->GetElementById("status-branch");
        if (branch && branch->IsClassSet("cm-hidden") == shown)
            branch->SetClass("cm-hidden", !shown);
        const GitStatus& s = vcs_->status();
        std::string name = shown ? s.headName() : "";
        if (shown && s.head.empty() && name.empty())
            name = "No commits";
        show("status-branch-name", name);
        // Commits to push and to pull, and what's on the way
        std::string sync;
        if (shown && s.ahead > 0)
            sync += "<svg src=\"codeman://icons/arrow-up.svg\"/>" + std::to_string(s.ahead);
        if (shown && s.behind > 0)
            sync += "<svg src=\"codeman://icons/arrow-down.svg\"/>" + std::to_string(s.behind);
        if (shown && !vcs_->networking().empty())
            sync += " " + vcs_->networking() + "…";
        if (Rml::Element* e = document_->GetElementById("status-sync"); e && e->GetInnerRML() != sync)
            e->SetInnerRML(sync);
    }
    updateLineChanges();
    updateBlames();
    trackLocation();
    if (logStale_ && !logLoading_ && tools_->visible("git"))
        loadLog();
    commitView_->setBusy(vcs_->pending() > 0);
    diffView_->update();
    renderBreadcrumb();
    updateIslandFocus();
    if (projectView_ == "Open Files" && tools_->visible("project"))
        renderOpenFiles();
    if (structure_) {
        // Only the file the Structure window shows has its outline found as it's parsed
        const bool shown = tools_->visible("structure");
        const Syntax* activeSyntax = tab ? tab->editor->syntax() : nullptr;
        if (tab != outlineTab_ || activeSyntax != outlineSyntax_ || shown != outlineShown_) {
            outlineTab_ = tab;
            outlineSyntax_ = activeSyntax;
            outlineShown_ = shown;
            for (int g = 0; g < editors_->groupCount(); ++g)
                for (EditorTab* t : editors_->tabs(g))
                    if (Syntax* syntax = t->editor->syntax())
                        syntax->setWantOutline(shown && t == tab);
        }
        if (shown) {
            structure_->show(tab);
            if (tab)
                structure_->select(tab->editor->caret());
        }
    }
    if (tools_->visible("notifications"))
        tools_->setBadge("notifications", false);
    // The active file's language server: its name and state, and its work in the progress area
    std::string serverText, serverProgress;
    if (tab && hasProject()) {
        const LanguageDef* language = packRegistry().forFile(tab->path);
        const LanguageServerDef* def = language ? packRegistry().serverFor(language->id) : nullptr;
        for (const LanguageServers::Status& s : servers_->statuses())
            if (def && s.id == def->id) {
                switch (s.state) {
                case LanguageServers::State::Starting:
                    serverText = s.name + ": starting";
                    break;
                case LanguageServers::State::Ready:
                    serverText = s.name;
                    break;
                case LanguageServers::State::Missing:
                    serverText = s.name + ": not found";
                    break;
                case LanguageServers::State::Downloading:
                    serverText = s.name + ": downloading";
                    break;
                case LanguageServers::State::Stopped:
                    serverText = s.name + ": stopped";
                    break;
                case LanguageServers::State::Crashed:
                    serverText = s.name + ": crashed";
                    break;
                }
                if (!s.progress.empty())
                    serverProgress = s.name + ": " + s.progress;
            }
    }
    show("status-lsp", serverText);
    if (Rml::Element* lsp = document_->GetElementById("status-lsp"))
        lsp->SetClass("cm-status-problem", serverText.find(':') != std::string::npos && serverText.find("starting") == std::string::npos);
    const std::string progress = !hasProject() ? ""
                                 : scanning_ ? "Indexing files…"
                                 : findInFiles_->searching() ? "Searching…"
                                 : cmake_->busy() ? (cmake_->kind() == CMakeProjects::Kind::Makefile ? "Loading Makefile…" : "Configuring CMake…")
                                 : builds_->busy()           ? builds_->title() + "…"
                                 : runs_->running()          ? "Running " + runs_->current() + "…"
                                 : debugs_->paused()         ? "Debugging " + debugs_->current() + ": paused"
                                 : debugs_->state() == Debugs::State::Running ? "Debugging " + debugs_->current() + "…"
                                 : tests_->state() == Tests::State::Running ? "Running tests…"
                                 : !debugs_->downloadProgress().empty() ? debugs_->downloadProgress()
                                                             : serverProgress;
    if (progress != shownProgress_) {
        shownProgress_ = progress;
        document_->GetElementById("status-progress")->SetClass("cm-hidden", progress.empty());
        setText(document_->GetElementById("status-progress-text"), progress);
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
    if (visible) {
        tools_->show("find", true);
    } else {
        tools_->hide("find");
        editors_->focusActive();
    }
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

// --- Phase 2.5: tool windows, the top bar and the status bar ---

void Workbench::addToolWindows()
{
    tools_->shortcutText = [this](const std::string& command) { return keymap_.shortcutText(command); };
    tools_->onFocusEditor = [this] { editors_->focusActive(); };

    tools_->add({.id = "project",
                 .title = "Project",
                 .icon = "folder",
                 .dock = Dock::Left,
                 .command = "view.toggleProject",
                 .create =
                     [](Rml::Element* content) {
                         content->SetInnerRML("<tm-lazy-column id=\"project-tree\"/>"
                                              "<div id=\"open-files\" class=\"tm-scroll cm-hidden\"/>");
                     },
                 .focus =
                     [this] {
                         if (projectView_ == "Open Files")
                             document_->GetElementById("open-files")->Focus();
                         else
                             project_->focus();
                     },
                 .actions = {{"codeman://icons/crosshair.svg", "Select Opened File", [this] { revealActive(); }},
                             {"codeman://icons/collapse-all.svg", "Collapse All", [this] { project_->collapseAll(); }}},
                 .views = {"Project", "Open Files"},
                 .view = [this] { return projectView_; },
                 .setView = [this](const std::string& view) { setProjectView(view); }});
    tools_->add({.id = "find",
                 .title = "Find",
                 .icon = "search",
                 .dock = Dock::Bottom,
                 .command = "view.toggleFind",
                 .focus = [this] { findInFiles_->focusToolWindow(); },
                 // Its results aren't kept, so an empty window doesn't come back with the project
                 .restore = false});
    tools_->add({.id = "notifications",
                 .title = "Notifications",
                 .icon = "bell",
                 .dock = Dock::Right,
                 .command = "view.toggleNotifications",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"notifications\" class=\"tm-scroll\"/>"); },
                 .focus = [this] { document_->GetElementById("notifications")->Focus(); },
                 .actions = {{"trash-2", "Clear All", [this] {
                                  notes_.clear();
                                  renderNotifications();
                              }}}});
    tools_->add({.id = "structure",
                 .title = "Structure",
                 .icon = "codeman://icons/structure.svg",
                 .dock = Dock::Left,
                 .command = "view.toggleStructure",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"structure\" class=\"tm-scroll\"/>"); },
                 .focus = [this] { document_->GetElementById("structure")->Focus(); }});
    tools_->add({.id = "problems",
                 .title = "Problems",
                 .icon = "codeman://icons/problems.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleProblems",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"problems\" class=\"tm-scroll\"/>"); },
                 .focus = [this] { document_->GetElementById("problems")->Focus(); }});
    tools_->add({.id = "javabuild",
                 .title = "Gradle",
                 .icon = "codeman://icons/build-tool.svg",
                 .dock = Dock::Right,
                 .command = "view.toggleJavaBuild",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"javabuild\"/>"); },
                 .focus = [this] { javaBuildView_->focus(); },
                 .actions = {{"refresh-cw", "Reload", [this] { reloadJavaBuild(); }}},
                 // Its views are the whole build (named for its tool) and its modules
                 .view = [this] { return javaModule_.empty() ? javaBuild_.name() : javaModule_; },
                 .setView = [this](const std::string& view) {
                     javaModule_ = view == javaBuild_.name() ? std::string() : view;
                     renderJavaBuild();
                 }});
    tools_->add({.id = "cmake",
                 .title = "CMake",
                 .icon = "codeman://icons/file-cmake.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleCMake",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"cmake\"/>"); },
                 .focus = [this] { cmakeView_->focus(); },
                 .actions = {{"refresh-cw", "Reload Project", [this] { cmake_->reload(); }},
                             {"x", "Stop", [this] { cmake_->stop(); }}},
                 // Its views are the project's profiles (showCMakeProfiles)
                 .view = [this] {
                     if (cmake_ && cmake_->kind() == CMakeProjects::Kind::Makefile)
                         return std::string("Makefile");
                     return cmake_ && cmake_->profile() ? "CMake: " + cmake_->profile()->displayName : std::string("CMake");
                 },
                 .setView = [this](const std::string& view) {
                     for (const CMakeProfile& p : cmake_->profiles())
                         if (view == "CMake: " + p.displayName)
                             cmake_->setProfile(p.name);
                 }});
    tools_->add({.id = "build",
                 .title = "Build",
                 .icon = "codeman://icons/build.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleBuild",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"build\"/>"); },
                 .focus = [this] { buildView_->focus(); },
                 .actions = {{"codeman://icons/build.svg", "Build", [this] { startBuild(BuildAction::Build); }},
                             {"x", "Stop", [this] { builds_->stop(); }}},
                 // Its output isn't kept
                 .restore = false});
    tools_->add({.id = "extensions",
                 .title = "Extensions",
                 .icon = "codeman://icons/extensions.svg",
                 .dock = Dock::Bottom,
                 .create =
                     [](Rml::Element* content) {
                         // The packs, and what they say: one shows at a time
                         content->SetInnerRML("<div id=\"extensions-manager\" class=\"cm-ext-manager\"/>"
                                              "<div id=\"extensions-log\" style=\"display: none\"/>");
                     },
                 .focus = [this] {
                     if (extensionsView_ == "Log")
                         extensionLog_->focus();
                 },
                 .actions = {{"plus", "Install Extension", [this] { showInstallChoices(nullptr); }},
                             {"refresh-cw", "Restart Extensions", [this] { commands_.run("extensions.restart"); }},
                             {"trash-2", "Clear Log", [this] { extensionLog_->clear(); }}},
                 .views = {"Installed", "Log"},
                 .view = [this] { return extensionsView_; },
                 .setView = [this](const std::string& view) { setExtensionsView(view); },
                 .restore = false});
    tools_->add({.id = "run",
                 .title = "Run",
                 .icon = "codeman://icons/run.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleRun",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"run\"/>"); },
                 .focus = [this] {
                     if (runs_->running())
                         runView_->focusInput();
                     else
                         runView_->focus();
                 },
                 .actions = {{"refresh-cw", "Rerun", [this] {
                                  if (!runs_->current().empty() && runs_->find(runs_->current())) {
                                      saveQuietly();
                                      runs_->run(runs_->current());
                                  }
                              }},
                             {"codeman://icons/stop.svg", "Stop", [this] { runs_->stop(); }}},
                 // Its output isn't kept
                 .restore = false});
    tools_->add({.id = "debug",
                 .title = "Debug",
                 .icon = "codeman://icons/debug.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleDebug",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"debug\"/>"); },
                 .focus = [this] { debugView_->focus(); },
                 .actions = {{"codeman://icons/resume.svg", "Resume Program", [this] { commands_.run("debug.resume"); }},
                             {"codeman://icons/pause.svg", "Pause Program", [this] { commands_.run("debug.pause"); }},
                             {"codeman://icons/step-over.svg", "Step Over", [this] { commands_.run("debug.stepOver"); }},
                             {"codeman://icons/step-into.svg", "Step Into", [this] { commands_.run("debug.stepInto"); }},
                             {"codeman://icons/step-out.svg", "Step Out", [this] { commands_.run("debug.stepOut"); }},
                             {"codeman://icons/stop.svg", "Stop", [this] { debugs_->stop(); }}},
                 .views = DebugView::paneNames(),
                 .view = [this] { return debugView_ ? debugView_->paneName() : std::string("Debugger"); },
                 .setView = [this](const std::string& view) {
                     debugView_->showPane(view);
                     showDebug();
                 },
                 .restore = false});
    tools_->add({.id = "commit",
                 .title = "Commit",
                 .icon = "codeman://icons/git-commit.svg",
                 .dock = Dock::Left,
                 .command = "view.toggleCommit",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"commit\"/>"); },
                 .focus = [this] { commitView_->focus(); },
                 .actions = {{"refresh-cw", "Refresh", [this] { vcs_->refresh(); }}}});
    tools_->add({.id = "git",
                 .title = "Git",
                 .icon = "codeman://icons/git-branch.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleGit",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"git-log\"/>"); },
                 .focus = [this] { gitLog_->focus(); },
                 .actions = {{"refresh-cw", "Refresh", [this] { loadLog(); }}}});
    tools_->add({.id = "terminal",
                 .title = "Terminal",
                 .icon = "codeman://icons/terminal.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleTerminal",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"terminal\"/>"); },
                 .focus = [this] { terminalView_->focus(); },
                 // Its shells aren't kept
                 .restore = false});
    tools_->add({.id = "tests",
                 .title = "Tests",
                 .icon = "codeman://icons/test.svg",
                 .dock = Dock::Bottom,
                 .command = "view.toggleTests",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"tests\"/>"); },
                 .focus = [this] { testsView_->focus(); },
                 .actions = {{"codeman://icons/run.svg", "Run All Tests", [this] { startTests({}); }},
                             {"refresh-cw", "Rerun Failed Tests", [this] { commands_.run("test.rerunFailed"); }},
                             {"codeman://icons/stop.svg", "Stop", [this] { tests_->stop(); }}}});
    tools_->add({.id = "hierarchy",
                 .title = "Hierarchy",
                 .icon = "codeman://icons/hierarchy.svg",
                 .dock = Dock::Right,
                 .command = "view.toggleHierarchy",
                 .create = [](Rml::Element* content) { content->SetInnerRML("<div id=\"hierarchy\" class=\"tm-scroll\"/>"); },
                 .focus = [this] { hierarchy_->focus(); },
                 .views = HierarchyView::modeNames(),
                 .view = [this] { return hierarchy_->modeName(); },
                 .setView = [this](const std::string& view) { hierarchy_->setMode(view); },
                 // Its tree isn't kept
                 .restore = false});
    tools_->load(nullptr);
    renderNotifications();

    listen(document_->GetElementById("open-files"), Rml::EventId::Click, [this](Rml::Event& event) {
        for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
            if (const Rml::Variant* path = e->GetAttribute("data-path")) {
                const fs::path file = path->Get<Rml::String>();
                app_.post([this, file, alive = std::weak_ptr<char>(alive_)] {
                    if (!alive.expired())
                        openFile(file);
                });
                return;
            }
    });
}

void Workbench::setProjectView(const std::string& view)
{
    projectView_ = view == "Open Files" ? view : "Project";
    const bool files = projectView_ == "Open Files";
    document_->GetElementById("project-tree")->SetClass("cm-hidden", files);
    document_->GetElementById("open-files")->SetClass("cm-hidden", !files);
    shownOpenFiles_.clear();
    if (files)
        renderOpenFiles();
    if (tools_->visible("project"))
        tools_->show("project", true); // the header shows the view's name
}

void Workbench::renderOpenFiles()
{
    std::vector<EditorTab*> tabs;
    for (int g = 0; g < editors_->groupCount(); ++g)
        for (EditorTab* tab : editors_->tabs(g))
            if (std::find_if(tabs.begin(), tabs.end(), [&](EditorTab* t) { return t->path == tab->path; }) == tabs.end())
                tabs.push_back(tab);
    const EditorTab* active = editors_->active();
    std::string key = active ? active->path.string() : "";
    for (const EditorTab* tab : tabs)
        key += '\n' + tab->path.string();
    if (key == shownOpenFiles_)
        return;
    shownOpenFiles_ = key;

    std::string rml;
    for (const EditorTab* tab : tabs) {
        const FileIcon icon = fileIcon(tab->path);
        const std::string where = relative(tab->path.parent_path());
        rml += "<div class=\"cm-open-file" + std::string(tab == active ? " cm-selected" : "") + "\" data-path=\"" +
               escapeRml(tab->path.string()) + "\">";
        rml += "<svg class=\"cm-tree-icon " + icon.tint + "\" src=\"" + icon.src + "\"/>";
        rml += "<span class=\"tm-body\">" + escapeRml(tab->path.filename().string()) + "</span>";
        if (!where.empty() && where != ".")
            rml += "<span class=\"tm-caption tm-faint\">" + escapeRml(where) + "</span>";
        rml += "</div>";
    }
    if (tabs.empty())
        rml = "<div class=\"cm-open-files-empty tm-body tm-muted\">No open files</div>";
    document_->GetElementById("open-files")->SetInnerRML(rml);
}

void Workbench::renderNotifications()
{
    Rml::Element* list = document_->GetElementById("notifications");
    if (!list)
        return;
    std::string rml;
    for (const auto& [time, text] : notes_)
        rml += "<div class=\"cm-note\"><span class=\"tm-caption tm-faint\">" + escapeRml(time) +
               "</span><span class=\"tm-body\">" + escapeRml(text) + "</span></div>";
    if (notes_.empty())
        rml = "<div class=\"cm-notes-empty tm-body tm-muted\">No notifications</div>";
    list->SetInnerRML(rml);
}

void Workbench::renderBreadcrumb()
{
    const EditorTab* tab = editors_->active();
    const std::string key = !hasProject() ? "" : root_.string() + "\n" + (tab ? tab->path.string() : "");
    if (key == shownCrumbs_)
        return;
    shownCrumbs_ = key;
    Rml::Element* crumbs = document_->GetElementById("status-breadcrumb");
    if (!hasProject()) {
        crumbs->SetInnerRML("");
        return;
    }
    // project › folder › file; the parts inside the project reveal themselves in the tree when clicked
    std::vector<std::pair<std::string, fs::path>> parts;
    parts.push_back({root_.filename().string(), root_});
    if (tab) {
        const fs::path rel = tab->path.lexically_relative(root_);
        if (rel.empty() || *rel.begin() == "..") {
            parts.clear();
            parts.push_back({tab->path.parent_path().filename().string(), {}});
            parts.push_back({tab->path.filename().string(), {}});
        } else {
            fs::path at = root_;
            for (const fs::path& part : rel) {
                at /= part;
                parts.push_back({part.string(), at});
            }
        }
    }
    std::string rml;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0)
            rml += "<svg class=\"cm-crumb-sep\" src=\"tm://icons/chevron-right.svg\"/>";
        rml += "<span class=\"cm-crumb tm-caption" + std::string(i + 1 == parts.size() ? " cm-last" : "") + "\"";
        if (!parts[i].second.empty())
            rml += " data-path=\"" + escapeRml(parts[i].second.string()) + "\"";
        rml += ">" + escapeRml(parts[i].first) + "</span>";
    }
    crumbs->SetInnerRML(rml);
}

void Workbench::updateIslandFocus()
{
    // The panel holding the keyboard focus gets an outline
    Rml::Element* island = nullptr;
    for (Rml::Element* e = app_.context()->GetFocusElement(); e; e = e->GetParentNode())
        if (e->IsClassSet("cm-island")) {
            island = e;
            break;
        }
    if (island == focusedIsland_.get())
        return;
    if (Rml::Element* old = focusedIsland_.get())
        old->SetClass("cm-island-focus", false);
    focusedIsland_ = island ? island->GetObserverPtr() : Rml::ObserverPtr<Rml::Element>();
    if (island)
        island->SetClass("cm-island-focus", true);
}

void Workbench::applyLayoutSettings()
{
    document_->SetClass("cm-compact", settings_.get("workbench.compact", false));
    // The main menu: a menu bar, or one button. "auto" is the button on Windows and Linux, as in the new IntelliJ UI
    std::string mode = settings_.get("workbench.mainMenu", std::string("auto"));
    if (mode == "auto") {
#ifdef __APPLE__
        mode = "menuBar";
#else
        mode = "button";
#endif
    }
    const bool bar = mode == "menuBar";
    document_->GetElementById("menus")->SetClass("cm-hidden", !bar);
    document_->GetElementById("main-menu-button")->SetClass("cm-hidden", bar);
}

void Workbench::openMainMenu(Rml::Element* anchor)
{
    std::vector<tmui::MenuItem> items;
    Rml::Element* menuBar = document_->GetElementById("menus");
    for (int i = 0; i < menuBar->GetNumChildren(); ++i) {
        Rml::Element* title = menuBar->GetChild(i);
        const Rml::Variant* menu = title->GetAttribute("data-menu");
        if (!menu)
            continue;
        const std::string name = menu->Get<Rml::String>();
        items.push_back({.text = title->GetInnerRML(), .onClick = [this, name, anchor] {
                             // After this menu has gone
                             app_.post([this, name, anchor, alive = std::weak_ptr<char>(alive_)] {
                                 if (!alive.expired())
                                     openMenu(name, anchor);
                             });
                         },
                         .trailingText = "›"});
    }
    tmui::Overlay overlay = tmui::openMenu(anchor, std::move(items), {.offsetY = 2.f, .minWidth = 200.f});
    // Each opens beside its item on hover, too
    if (overlay.isOpen()) {
        int index = 0;
        for (int i = 0; i < menuBar->GetNumChildren(); ++i) {
            const Rml::Variant* menu = menuBar->GetChild(i)->GetAttribute("data-menu");
            if (!menu)
                continue;
            addSubmenu(overlay, index++, [this, name = menu->Get<Rml::String>(), anchor] { return menuItems(name, anchor); });
        }
    }
}

void Workbench::openProjectMenu(Rml::Element* anchor)
{
    std::vector<tmui::MenuItem> items;
    for (const RecentProject& project : recent_.all())
        items.push_back({.text = project.name, .onClick = [this, path = project.path] { openProject(path); },
                         .icon = "folder", .trailingText = project.path, .selected = fs::path(project.path) == root_});
    items.push_back({.text = "Open Folder…", .onClick = [this] { pickFolder(); }, .icon = "plus"});
    items.push_back({.text = "Close Project", .onClick = [this] { closeProject(); }, .icon = "x", .enabled = hasProject()});
    anchor->SetClass("cm-open", true);
    tmui::openMenu(anchor, std::move(items),
                   {.offsetY = 2.f, .minWidth = 320.f, .onClose = [anchor] { anchor->SetClass("cm-open", false); }});
}

// --- Phase 3: language servers ---

void Workbench::diagnosticsChanged(const fs::path& file)
{
    const auto& all = servers_->diagnostics();
    const auto it = all.find(file);
    if (EditorTab* tab = editors_->find(file))
        tab->editor->setDiagnostics(it == all.end() ? std::vector<Diagnostic>{} : it->second, servers_->utf8(file));
    problems_->show(all, [this](const fs::path& folder) { return relative(folder); });
    tools_->setBadge("problems", problems_->errors() > 0);
    app_.requestRedraw();
}

void Workbench::goTo(const fs::path& file, LspPosition position, bool utf8)
{
    // Where we were, for Back
    if (EditorTab* from = editors_->active()) {
        navigationBack_.push_back({from->path, from->editor->caret()});
        if (navigationBack_.size() > 100)
            navigationBack_.erase(navigationBack_.begin());
        navigationForward_.clear();
    }
    EditorTab* tab = editors_->open(file);
    if (!tab)
        return;
    const std::size_t offset = fromLspPosition(tab->editor->buffer(), position, utf8);
    tab->editor->select(offset, offset);
    tab->editor->revealCaret(true);
    tab->editor->focusEditor();
}

void Workbench::navigate(bool back)
{
    auto& from = back ? navigationBack_ : navigationForward_;
    auto& to = back ? navigationForward_ : navigationBack_;
    while (!from.empty()) {
        const auto [path, offset] = from.back();
        from.pop_back();
        EditorTab* tab = editors_->open(path);
        if (!tab)
            continue; // gone since
        if (EditorTab* here = editors_->active(); here && here != tab)
            to.push_back({here->path, here->editor->caret()});
        else if (here)
            to.push_back({here->path, here->editor->caret()});
        tab->editor->select(std::min(offset, tab->editor->buffer().length()), std::min(offset, tab->editor->buffer().length()));
        tab->editor->revealCaret(true);
        tab->editor->focusEditor();
        return;
    }
}

void Workbench::serverMenu(Rml::Element* anchor)
{
    EditorTab* tab = editors_->active();
    const LanguageDef* language = tab ? packRegistry().forFile(tab->path) : nullptr;
    const LanguageServerDef* def = language ? packRegistry().serverFor(language->id) : nullptr;
    if (!def)
        return;
    std::vector<tmui::MenuItem> items;
    for (const LanguageServers::Status& s : servers_->statuses()) {
        if (s.id != def->id)
            continue;
        tmui::MenuItem info;
        info.text = s.state == LanguageServers::State::Missing ? "Not found" : s.detail;
        info.enabled = false;
        items.push_back(std::move(info));
        tmui::MenuItem restart;
        restart.text = "Restart " + s.name;
        restart.onClick = [this, id = s.id] { servers_->restart(id); };
        items.push_back(std::move(restart));
        if (s.state == LanguageServers::State::Ready || s.state == LanguageServers::State::Starting) {
            tmui::MenuItem stop;
            stop.text = "Stop " + s.name;
            stop.onClick = [this, id = s.id] { servers_->stop(id); };
            items.push_back(std::move(stop));
        }
        if (const std::string offer = servers_->downloadable(s.id); s.state == LanguageServers::State::Missing && !offer.empty()) {
            tmui::MenuItem get;
            get.text = "Download " + offer;
            get.onClick = [this, id = s.id] { servers_->download(id); };
            items.push_back(std::move(get));
        }
        if (s.state == LanguageServers::State::Downloading) {
            tmui::MenuItem cancel;
            cancel.text = "Cancel the Download";
            cancel.onClick = [this, id = s.id] { servers_->cancelDownload(id); };
            items.push_back(std::move(cancel));
        }
        if (s.state == LanguageServers::State::Missing && !def->install.empty()) {
            tmui::MenuItem how;
            how.text = "How to install it";
            how.onClick = [this, text = def->install] { message(text); };
            items.push_back(std::move(how));
        }
    }
    if (!items.empty())
        tmui::openMenu(anchor, std::move(items), {.offsetY = -4.f, .minWidth = 260.f});
}

} // namespace cm
