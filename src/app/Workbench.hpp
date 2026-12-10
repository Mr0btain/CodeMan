#pragma once

// CodeMan's main window: the welcome screen with recent projects, or a project: the editors and tool windows as
// rounded panels, the tool-window bars down both sides, a top bar and a status bar. Everything the user can do is a command in commands(), reached from the menus, the keymap and
// Find Action alike.

#include "EditorArea.hpp"
#include "FindInFilesView.hpp"
#include "Timers.hpp"
#include "ProjectView.hpp"
#include "CodeCompletion.hpp"
#include "Annotations.hpp"
#include "CodeInsight.hpp"
#include "CMakeProjects.hpp"
#include "CMakeView.hpp"
#include "Builds.hpp"
#include "DebugView.hpp"
#include "TerminalView.hpp"
#include "Vcs.hpp"
#include "CommitView.hpp"
#include "DiffView.hpp"
#include "GitLogView.hpp"
#include "JavaBuildView.hpp"
#include "ProcessRunner.hpp"
#include "Debugs.hpp"
#include "OutputView.hpp"
#include "Runs.hpp"
#include "Tests.hpp"
#include "TestsView.hpp"
#include "HierarchyView.hpp"
#include "Refactoring.hpp"
#include "LanguageServers.hpp"
#include "ProblemsView.hpp"
#include "QuickOpen.hpp"
#include "StructureView.hpp"
#include "ToolWindows.hpp"
#include "Tooltips.hpp"

#include "core/Commands.hpp"
#include "core/FileWatcher.hpp"
#include "core/Settings.hpp"
#include "core/Updates.hpp"
#include "ExtensionPanel.hpp"
#include "ext/Installer.hpp"
#include "ext/Packs.hpp"
#include "ext/WasmHost.hpp"
#include "project/FileTree.hpp"
#include "project/JavaProject.hpp"
#include "project/JdkDownload.hpp"
#include "project/NewProject.hpp"

#include <tmui/components/Dialog.hpp>
#include <tmui/components/Menu.hpp>
#include <tmui/Overlay.hpp>
#include "project/Jdks.hpp"
#include "project/Session.hpp"
#include "syntax/SymbolIndex.hpp"
#include "ui/Keymap.hpp"

#include <RmlUi/Core/ObserverPtr.h>

#include <atomic>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <thread>

namespace tmui {
class App;
}
namespace Rml {
class ElementDocument;
class Element;
} // namespace Rml

namespace cm {

/** What extension permission [name] lets an extension do, for the user deciding */
std::string permissionMeaning(const std::string& name);

class Workbench {
public:
    /** [dataDir] holds settings.json, the recent projects and each project's session */
    Workbench(tmui::App& app, Rml::ElementDocument* document, std::filesystem::path dataDir);
    ~Workbench();

    bool openProject(const std::filesystem::path& root);
    void closeProject();
    /** Saves files and the session; call before quitting */
    void shutdown();
    /** Call after each rendered frame: brings the status bar and title up to date */
    void afterFrame();
    /** Call after every frame, drawn or not: saving after a pause or when the window loses focus */
    void tick();
    /** Opens [path] with [offset, offset + length) selected and in view */
    void openAt(const std::filesystem::path& path, std::size_t offset, std::size_t length);

    bool hasProject() const { return !root_.empty(); }
    const std::filesystem::path& root() const { return root_; }
    EditorArea& editors() { return *editors_; }
    ProjectView& project() { return *project_; }
    QuickOpen& quickOpen() { return quick_; }
    /** Where the user's packs are installed */
    const std::filesystem::path& extensionsFolder() const { return extensionsDir_; }
    /** Installs from [origin] as the Install menu would: copied in on a thread, then the user is asked */
    void installExtensionFrom(const InstallOrigin& origin) { installExtension(origin); }
    bool installingExtension() const { return installJob_ != nullptr; }
    void showExtensionsView(const std::string& view) { setExtensionsView(view); }
    /** A code extension's tool window's content, or null */
    ExtensionPanel* extensionPanel(const std::string& id)
    {
        const auto it = extensionPanels_.find(id);
        return it == extensionPanels_.end() ? nullptr : it->second.get();
    }
    /** Attach to Process: the running processes to pick from (the project's own first), by name, id or command line */
    void attachToProcess(std::string query = {});
    FindInFilesView& findInFiles() { return *findInFiles_; }
    bool findWindowVisible() const { return tools_->visible("find"); }
    ToolWindows& toolWindows() { return *tools_; }
    StructureView& structure() { return *structure_; }
    LanguageServers& languageServers() { return *servers_; }
    ProblemsView& problems() { return *problems_; }
    CodeInsight& insight() { return *insight_; }
    CodeCompletion& completion() { return *completion_; }
    Refactoring& refactoring() { return *refactoring_; }
    HierarchyView& hierarchy() { return *hierarchy_; }
    CMakeProjects& cmake() { return *cmake_; }
    /** The session as it would be saved now, for tests */
    Session currentSession() { return captureSession(); }
    CMakeView& cmakeView() { return *cmakeView_; }
    Builds& builds() { return *builds_; }
    OutputView& buildView() { return *buildView_; }
    Runs& runs() { return *runs_; }
    OutputView& runView() { return *runView_; }
    Tests& tests() { return *tests_; }
    TestsView& testsView() { return *testsView_; }
    Debugs& debugs() { return *debugs_; }
    DebugView& debugView() { return *debugView_; }
    TerminalView& terminalView() { return *terminalView_; }
    Vcs& vcs() { return *vcs_; }
    CommitView& commitView() { return *commitView_; }
    DiffView& diffView() { return *diffView_; }
    /** Code extensions (Phase 8): the host they run in, and the Extensions window's log */
    ExtensionHost& extensionHost() { return *extensions_; }
    OutputView& extensionLog() { return *extensionLog_; }
    /** Loads the packs in [dir]'s folders, and starts the code extensions among them (the data folder's at start) */
    void loadExtensions(const std::filesystem::path& dir);
    /** Shows [path]'s diff for its row in the Commit window */
    void showChangeDiff(const std::filesystem::path& path, CommitView::Group group);
    /** Commits what's staged, asking first if the repository's own commands (hooks, signing) would run */
    void commitChanges(const std::string& message, bool amend);
    GitLogView& gitLog() { return *gitLog_; }
    /** Reads the log again into the Git window */
    void loadLog();
    /** Switches to [branch]; a remote one ("origin/x") is checked out as a local branch that tracks it */
    void checkoutBranch(const std::string& branch, bool remote);
    /** Makes branch [name] at HEAD and switches to it */
    void createBranch(const std::string& name);
    /** Fetch, pull or push, asking first if the repository's own commands would run */
    void syncRepository(GitOperation operation);
    /** Shows or hides git blame in the active editor's gutter */
    void toggleBlame();
    /** Shows [commit] in the Git window, selected */
    void showCommit(const std::string& hash);
    /** The branches popup (also the status bar's branch) */
    void showBranches();
    /** Go to Class and Go to Symbol: the project's symbols, and a language server's where one runs */
    void gotoSymbol(bool classes, std::string query = {});
    /** Recent Locations: places visited and edited, newest first; [changedOnly] keeps the edited ones */
    void recentLocations(bool changedOnly);
    const SymbolIndex& symbols() const { return symbols_; }
    /** Opens [path] with the caret on [name] in [line] (its start if the name isn't there), for Back */
    void openAtLine(const std::filesystem::path& path, std::size_t line, const std::string& name);
    bool indexingSymbols() const { return symbolsBuilding_; }
    struct RecentLocation {
        std::filesystem::path path;
        std::size_t line = 0;
        bool changed = false;
    };
    const std::vector<RecentLocation>& recentLocationList() const { return recentLocations_; }
    void searchEverywhere();
    /** The JDKs found on this machine, newest first */
    const std::vector<Jdk>& jdks() const { return jdks_; }
    /** The project's JDK: the one chosen, or pickJdk's; null if there's none */
    const Jdk* projectJdk() const;
    /** Makes [home] the project's JDK (empty: CodeMan picks) */
    void setProjectJdk(const std::filesystem::path& home);
    /** The Project JDK popup */
    void chooseJdk();
    /**
     * Downloads [distribution]'s newest build of Java [major] into the data folder (jdks/); with [forProject], makes
     * it the project's JDK once it's there. [automatic]: started because something needed it
     */
    void downloadJdk(const std::string& distribution, int major, bool forProject, bool automatic = false);
    bool downloadingJdk() const { return jdkCancel_ != nullptr; }
    void cancelJdkDownload();
    /** Where the JDK list comes from (the Disco API); [allowFile] lets a file:// stand-in serve it, for the self-test */
    void setJdkSource(const std::string& base, bool allowFile);
    /** Where the update check asks (kUpdateUrl; a file:// URL with [allowFile], for the self-test) */
    void setUpdateSource(const std::string& url, bool allowFile);
    /**
     * Asks the release feed whether there's a newer CodeMan (UpdateCheck.cpp). [asked]: the user chose Check for
     * Updates, so the answer is always said; on its own, only a new version is, once
     */
    void checkForUpdates(bool asked);
    bool checkingForUpdates() const { return updateThread_.joinable(); }
    /** The newer release the last check found, if any */
    const std::optional<Release>& availableUpdate() const { return availableUpdate_; }
    /**
     * If CodeMan crashed since it was last shown, says so and offers to report it as a GitHub issue the user reads
     * and sends (CrashReporter.cpp). Every report there is marked shown either way
     */
    void showCrashReports();
    /** Where settings, sessions and downloads are kept */
    const std::filesystem::path& dataDir() const { return dataDir_; }
    /** As when a project or a server needs Java [minimum] and there's none; for the self-test */
    void needJdkForTest(int minimum) { needJdk(minimum); }
    /** The New Project dialog */
    void showNewProject();
    /**
     * Writes [project], opens it, trusts it, gives it [jdkHome] (empty: downloads Temurin) and opens its main file;
     * then adds its build's wrapper once there's a Gradle or Maven and a JDK to run. False with [error] if it couldn't
     */
    bool createNewProject(const NewProject& project, const std::filesystem::path& jdkHome, std::string& error);
    /** The New Project dialog is open */
    bool newProjectOpen() const { return newProjectDialog_.isOpen(); }
    /** A new project's wrapper is waiting for its build tool or JDK, or being made */
    bool wrapperPending() const { return pendingWrapper_.has_value(); }
    /** Downloads the Gradle or Maven the project's build needs (the java pack's pinned one) */
    void downloadBuildTool(bool automatic = false);
    bool downloadingBuildTool() const { return buildToolCancel_ != nullptr; }
    /** Where downloaded JDKs go */
    std::filesystem::path jdkDownloadFolder() const { return dataDir_ / "jdks"; }
    /** Lets CodeMan run the project's builds: CMake, make, and Gradle or Maven imports in JDT LS */
    void trustProject();
    bool projectTrusted() const { return projectTrusted_; }
    /** The project's Gradle or Maven build, as its files say */
    const JavaBuild& javaBuild() const { return javaBuild_; }
    JavaBuildView& javaBuildView() { return *javaBuildView_; }
    /** Reads the build's files again, and its Gradle tasks if it's trusted */
    void reloadJavaBuild();
    /** Runs Gradle tasks or Maven phases in the Build window, in the module the window shows; false if it can't */
    bool runJavaGoals(const std::vector<std::string>& goals, std::optional<std::string> module = std::nullopt);
    /** What the top bar's Run runs in a Gradle or Maven project: a task (or phase), or a main class's configuration */
    struct JavaRunChoice {
        bool task = true;
        std::string name;
        std::string module;
        bool operator==(const JavaRunChoice&) const = default;
    };
    /** The one chosen, or last run; else the build's "run" task, a main class, or "build" ("package") */
    JavaRunChoice javaRunChoice() const;
    void chooseJavaRun(JavaRunChoice choice);
    /** Runs javaRunChoice(): the task in the Build window, the main class in the Run window */
    bool runJavaChoice();
    /** The top bar runs Gradle or Maven: a project with such a build and no CMake (or Makefile) one */
    bool javaRunMode() const;
    /** The choices the top bar's menu offers */
    std::vector<JavaRunChoice> javaRunChoices() const;
    bool gradleTasksLoading() const { return tasksLoading_; }
    /** Runs JUnit tests through Gradle or Maven: all, or [names] ("GreeterTest.greets()") */
    void runJavaTests(const std::vector<std::string>& names);
    /** Asks JDT LS (java-debug) for the project's main classes again, for run configurations */
    void refreshJavaMains();
    /** Finds the Kotlin files' main functions again (from the symbol index), for run configurations */
    void refreshKotlinMains();
    /** The project has Kotlin sources: JVM programs run and debug through kotlin-lsp */
    bool hasKotlin() const { return hasKotlin_; }
    /**
     * Runs a command in kotlin-lsp (workspace/executeCommand), starting it first if it isn't running; [done] on the UI
     * thread with its result, or why it failed
     */
    void kotlinCommand(const std::string& command, nlohmann::json arguments,
                       std::function<void(const nlohmann::json& result, const std::string& why)> done);
    /**
     * Runs a java-debug command in JDT LS (workspace/executeCommand); [done] on the UI thread with its result, or why
     * it failed
     */
    void javaCommand(const std::string& command, nlohmann::json arguments,
                     std::function<void(const nlohmann::json& result, const std::string& why)> done);
    Breakpoints& breakpoints() { return breakpoints_; }
    Annotations& annotations() { return *annotations_; }
    /** Notifications, newest first: (time, text) */
    const std::vector<std::pair<std::string, std::string>>& notifications() const { return notes_; }
    CommandRegistry& commands() { return commands_; }
    Settings& settings() { return settings_; }
    const Keymap& keymap() const { return keymap_; }
    const FileIndex& index() const { return index_; }
    bool indexing() const { return scanning_; }
    bool projectVisible() const { return tools_->visible("project"); }
    std::string statusText() const { return statusText_; }

private:
    void diagnosticsChanged(const std::filesystem::path& file);
    /** Opens [file] at [position], remembering where we were for Back */
    void goTo(const std::filesystem::path& file, LspPosition position, bool utf8);
    void navigate(bool back);
    void serverMenu(Rml::Element* anchor);
    void addCommands();
    void openMenu(const std::string& menu, Rml::Element* anchor);
    void openRecentMenu(Rml::Element* anchor);
    /** A menu's items: its commands, then those extensions put in it */
    std::vector<tmui::MenuItem> menuItems(const std::string& menu, Rml::Element* anchor);
    std::vector<tmui::MenuItem> recentItems();
    /** Hovering another title of the menu bar while [overlay] is open opens that menu */
    void followMenuBar(tmui::Overlay overlay, Rml::Element* anchor);
    /** The item at [index] of the open menu [parent] opens [items] beside it on hover */
    void addSubmenu(tmui::Overlay parent, int index, std::function<std::vector<tmui::MenuItem>()> items);
    void onKeyDown(Rml::Event& event);
    bool runEditorShortcut(Rml::Event& event);
    void gotoLine();
    void showConflict(EditorTab& tab);
    void setFindWindowVisible(bool visible);
    void statusMenu(const std::string& which, Rml::Element* anchor);
    std::size_t replaceInFiles(const std::vector<FileMatches>& files, const Matcher& matcher, const std::string& with);
    FindInFilesOptions findOptions();
    void saveQuietly();
    void applySettings();
    Excludes excludes() const;
    void showWelcome();
    void renderRecent();
    void pickFolder();
    void showSettings();
    /** A section of the Settings window: "appearance", "editor" or "files" */
    void renderSettingsSection(Rml::Element* body, const std::string& section);
    /** The Settings window's keymap: commands to search, each rebound by pressing its new keys */
    void renderKeymapSettings(Rml::Element* body);
    std::string settingsSection_ = "appearance";
    std::string keymapQuery_;
    /** Shows only the tool-window buttons that apply to the open project */
    void updateToolAvailability();
    /** The font family that couldn't be found, said once */
    std::string fontError_;
    /** editor.occurrences, as the editor draws it */
    EditorElement::OccurrenceStyle occurrenceStyle() const;
    void showAbout();
    void openUserSettings();
    /** A snackbar (with [action], when given), kept in Notifications */
    void message(const std::string& text, const std::string& action = {}, std::function<void()> onAction = {});
    void status(const std::string& text);

    void gotoFile(std::string query = {});
    void findAction(std::string query = {});
    std::vector<QuickItem> processItems(const std::string& query, std::size_t count);
    void recentFiles();
    std::vector<QuickItem> fileItems(const std::string& query, std::size_t count);
    std::vector<QuickItem> actionItems(const std::string& query, std::size_t count);

    void addToolWindows();
    void setProjectVisible(bool visible);
    void setProjectView(const std::string& view);
    void renderOpenFiles();
    void renderNotifications();
    void renderBreadcrumb();
    void updateIslandFocus();
    void applyLayoutSettings();
    void openMainMenu(Rml::Element* anchor);
    void openProjectMenu(Rml::Element* anchor);
    void revealActive();
    void onDiskChange(const std::set<std::filesystem::path>& folders);
    bool isExcluded(const std::filesystem::path& path) const;
    void startScan();
    Session captureSession();
    void saveSessionNow();
    std::string relative(const std::filesystem::path& path) const;
    void openFile(const std::filesystem::path& path);
    void noteRecentFile(const std::filesystem::path& path);

    tmui::App& app_;
    Rml::ElementDocument* document_;
    std::filesystem::path dataDir_;
    Settings settings_;
    CommandRegistry commands_;
    Keymap keymap_;
    RecentProjects recent_;
    std::unique_ptr<EditorArea> editors_;
    std::unique_ptr<ProjectView> project_;
    QuickOpen quick_;
    std::unique_ptr<Timers> timers_;
    std::unique_ptr<Tooltips> tooltips_;
    std::unique_ptr<ToolWindows> tools_;
    std::unique_ptr<FindInFilesView> findInFiles_;
    std::unique_ptr<StructureView> structure_;
    std::unique_ptr<LanguageServers> servers_;
    std::unique_ptr<ProblemsView> problems_;
    std::unique_ptr<CodeInsight> insight_;
    std::unique_ptr<CodeCompletion> completion_;
    std::unique_ptr<Refactoring> refactoring_;
    std::unique_ptr<HierarchyView> hierarchy_;
    std::unique_ptr<CMakeProjects> cmake_;
    std::unique_ptr<CMakeView> cmakeView_;
    /** The CMake window's header: its profiles */
    void showCMakeProfiles();
    std::unique_ptr<Builds> builds_;
    std::unique_ptr<OutputView> buildView_;
    std::unique_ptr<OutputView> extensionLog_;
    std::unique_ptr<ExtensionHost> extensions_;
    /** The commands code extensions added, and whose they are */
    std::map<std::string, std::string> extensionCommands_;
    /** Commands extensions declared for menus: (menu, command), in the order they came */
    std::vector<std::pair<std::string, std::string>> extensionMenuItems_;
    /** Status bar items extensions set, by "<ext>/<id>" */
    struct ExtensionStatus {
        std::string ext;
        Rml::Element* element = nullptr;
        std::string tooltip;
        std::optional<std::string> command;
    };
    std::map<std::string, ExtensionStatus> extensionStatus_;
    /** Adds the commands pack [pack] declares, with their keys and menu items */
    void addDeclaredCommands(const PackInfo& pack);
    /** Whether extension [ext] may run command [id]: its own, or one of the few that only show or move things */
    bool extensionMayRun(const std::string& ext, const std::string& id) const;
    /**
     * [path] from extension [ext], made absolute and checked to be in the project ([write]: and not a file git or the
     * build acts on by itself). Anywhere, for one granted files. An error, or empty with [out] set
     */
    std::string extensionPath(const std::string& ext, const std::string& path, std::filesystem::path& out,
                              bool write) const;
    /** Tells subscribed extensions */
    void extensionEvent(ExtensionEvent::Kind kind, const std::filesystem::path& path);
    void setExtensionStatus(const std::string& ext, const std::string& id, const std::string& text,
                            const std::string& tooltip, const std::optional<std::string>& command);
    void removeExtensionStatus(const std::string& ext);
    /** Lines and columns (bytes) to an offset in [buffer]; false if it's past a line's end or the last line */
    static bool extensionOffset(const TextBuffer& buffer, const ExtensionPosition& at, std::size_t& offset);
    /** Starts the code extension in pack [id] (again), unless it's turned off in settings */
    void startCodeExtension(const std::string& id);
    /** A pack's name, for messages about it */
    std::string extensionName(const std::string& id) const;

    // Part 3: permissions, and the servers and debug adapters extensions start
    /**
     * The user's answer about extension [ext]'s permission [name], from their own settings
     * (extensions.permissions), never the project's: none if they haven't been asked
     */
    std::optional<bool> permissionAnswer(const std::string& ext, const std::string& name) const;
    void setPermissionAnswers(const std::string& ext, const std::vector<std::string>& names, bool allow);
    /** What pack [pack] asked for and the user allowed (ExtensionPermission bits) */
    std::uint32_t grantedPermissions(const PackInfo& pack) const;
    /** Asks the user about [names] for pack [id] (one dialog at a time), then starts it */
    void askExtensionPermissions(const std::string& id, std::vector<std::string> names);
    void showNextPermissionAsk();
    /** The Extension Permissions command: every permission asked for, to allow or not */
    void showExtensionPermissions();
    std::deque<std::pair<std::string, std::vector<std::string>>> permissionAsks_;
    bool askingPermissions_ = false;
    /** Extensions whose ask was closed without an answer: asked again at the next start of CodeMan */
    std::set<std::string> permissionsPostponed_;
    /** Servers extensions added: id to the extension's */
    std::map<std::string, std::string> extensionServers_;
    struct ExtensionAdapter {
        std::string ext;
        ExtensionDebugAdapter adapter;
    };
    std::map<std::string, ExtensionAdapter> extensionAdapters_;
    /** Takes away the servers and debug adapters [ext] added: the packs' serve their languages again */
    void removeExtensionServers(const std::string& ext);
    /** The open files of [languages] go to their server, as it changed */
    void reopenForLanguages(const std::vector<std::string>& languages);

    // Part 4: tool windows extensions fill
    /** Tool windows extensions declared: id to the extension's */
    std::map<std::string, std::string> extensionWindows_;
    std::map<std::string, std::unique_ptr<ExtensionPanel>> extensionPanels_;
    /** Those showing when last looked, to tell the extension when that changes */
    std::set<std::string> extensionWindowsShown_;
    /** Adds the tool windows pack [pack] declares, each with a command to show it */
    void addDeclaredToolWindows(const PackInfo& pack);
    /** The panels of extension [ext] show [title] and [text] in place of what it put there */
    void extensionPanelsMessage(const std::string& ext, const std::string& title, const std::string& text);
    /** Tool windows were shown or hidden: their extensions hear of it */
    void extensionWindowsChanged();

    // Part 5: the extension manager (ExtensionManager.cpp)
    /** The user's packs: <data>/extensions */
    std::filesystem::path extensionsDir_;
    /** What waits for CodeMan to restart: pack id to what happened ("installed", "removed", "turned off"...) */
    std::map<std::string, std::string> restartNeeded_;
    /** Why each extension last stopped, when it wasn't asked to; until it starts again */
    std::map<std::string, std::string> extensionTrouble_;
    /** The install in progress: where from, and the job to cancel. Its thread posts the result */
    std::shared_ptr<InstallJob> installJob_;
    std::string installingFrom_;
    std::thread installThread_;
    /** "Installed" or "Log": what the Extensions window shows */
    std::string extensionsView_ = "Installed";
    /** Off in the user's own settings (extensions.<id>.enabled: false); never the project's */
    bool extensionEnabled(const std::string& id) const;
    /** The Extensions window's list of packs, made again */
    void renderExtensionManager();
    void setExtensionsView(const std::string& view);
    /** Install from a folder, a .cmx archive or a git URL: a menu under [anchor], or a quick pick */
    void showInstallChoices(Rml::Element* anchor);
    void pickExtensionFolder();
    void pickExtensionArchive();
    void askExtensionGitUrl();
    /** Copies the pack from [origin] in beside the others, on a thread, then asks the user. [updating]: its id */
    void installExtension(const InstallOrigin& origin, const std::string& updating = {});
    /** What's staged and what it does, to install or not */
    void confirmExtensionInstall(StagedPack staged, const std::string& updating);
    void finishExtensionInstall(const StagedPack& staged);
    void updateExtension(const std::string& id);
    void setExtensionEnabled(const std::string& id, bool enabled);
    /** Asks, then takes the pack in [folder] out; [id] empty for one that doesn't load */
    void removeExtension(const std::string& id, const std::filesystem::path& folder);
    /** Loads the code extension in [folder] while CodeMan runs: its commands, windows, and starts it. False if it can't */
    bool loadCodeExtensionNow(const std::filesystem::path& folder);
    /** Forgets what the user allowed extension [id] to do (a different pack has its id now, or it's gone) */
    void forgetPermissionAnswers(const std::string& id);
    void showExtensionMenu(Rml::Element* anchor, const std::string& id, const std::filesystem::path& folder);
    std::unique_ptr<Runs> runs_;
    std::unique_ptr<OutputView> runView_;
    std::unique_ptr<Tests> tests_;
    std::unique_ptr<TestsView> testsView_;
    Breakpoints breakpoints_;
    std::unique_ptr<Debugs> debugs_;
    std::unique_ptr<DebugView> debugView_;
    std::unique_ptr<TerminalView> terminalView_;
    std::unique_ptr<Vcs> vcs_;
    int vcsTimer_ = 0;
    /** Grows when the status or a base text changes, so every tab's markers are found again */
    std::uint64_t vcsVersion_ = 0;
    struct LineChangeKey {
        std::uint64_t state = 0, length = 0, vcs = 0;
        bool operator==(const LineChangeKey&) const = default;
    };
    std::map<const EditorTab*, LineChangeKey> lineChangeKeys_;
    /** The gutter's changed lines, for tabs whose text or base changed */
    void updateLineChanges();
    /** Reads git status again soon */
    void vcsChanged();
    std::string vcsClass(const std::filesystem::path& path) const;
    std::unique_ptr<CommitView> commitView_;
    std::unique_ptr<DiffView> diffView_;
    /** The repository's own commands the user let run (Session::gitAllowedCommands) */
    std::vector<std::string> gitAllowedCommands_;
    /**
     * Runs [go] after asking whether [operation] may run the repository's own commands (hooks, signing, credential
     * helpers), unless there are none or the user said yes to exactly these. [go] gets false for "Without Them"
     */
    void withRepositoryCommands(GitOperation operation, const std::string& what, std::function<void(bool)> go);
    std::unique_ptr<GitLogView> gitLog_;
    bool logStale_ = true;
    bool logLoading_ = false;
    /** HEAD and the branch when the log was read: a change reads it again */
    std::string logHead_;
    /** A commit to select once the log has it */
    std::string logSelect_;
    void showCommitDetails(const GitCommit& commit);
    void showCommitFileDiff(const GitCommit& commit, const GitCommitFile& file);
    void newBranchDialog();
    // git blame per open editor: the text it was run on, and its lines
    struct Blame {
        std::string text;
        std::string head;
        std::vector<GitBlameLine> lines;
        /** The commit of each line shown now */
        std::vector<std::string> shown;
        bool loading = false;
        std::uint64_t state = std::uint64_t(-1);
    };
    std::map<const EditorTab*, Blame> blames_;
    void runBlame(EditorTab& tab);
    void updateBlames();
    void runCommit(const std::string& message, bool amend, bool repositoryCommands);
    /** The active editor's text against HEAD */
    void showFileDiff();
    void renderCommitView();
    /** Whether the IDE takes a key from the terminal: tool windows, Go to File, Settings; never Escape or Ctrl+letter */
    bool terminalShortcut(Rml::Event& event);
    bool debugRenderPending_ = false;
    /** Saves the files and debugs the chosen configuration, showing the Debug window */
    void startDebug();
    /** What compiled the project's code, which decides the debugger (adapterOrder) */
    DebugToolchain debugToolchain() const;
    /** What Debug or Attach was doing when no debugger was found: done again once one is downloaded */
    std::function<void()> debugRetry_;
    /** The debugger download failed or was cancelled: it isn't started again on its own */
    bool debugDownloadFailed_ = false;
    /** Toggles a breakpoint on [line] of [file] (from 0) */
    void toggleBreakpoint(const std::filesystem::path& file, std::size_t line);
    /** Edits the breakpoint on [line] of [file]: its condition, hit count and log message; adds one if there's none */
    void editBreakpoint(const std::filesystem::path& file, std::size_t line);
    /** Edits the function breakpoint [name], or adds one when it's empty */
    void editFunctionBreakpoint(const std::string& name);
    /** [file]'s line breakpoints changed (all kinds when empty): redraw, tell the debugger, and keep them */
    void breakpointsEdited(const std::filesystem::path& file);
    void functionBreakpointsEdited();
    /** The Debug window's breakpoint rows, by DebugView's keys */
    void openBreakpoint(const std::string& key);
    void enableBreakpoint(const std::string& key, bool enabled);
    void editBreakpoint(const std::string& key);
    void removeBreakpoint(const std::string& key);
    void removeAllBreakpoints();
    /** Draws [file]'s breakpoints in its editors (all files when empty), and where the debugged program stopped */
    void showBreakpoints(const std::filesystem::path& file = {});
    /** Redraws the Debug window after this frame's changes */
    void showDebug();
    /** Shows the paused frame's values at the ends of its lines, in the editor (debugger.inlineValues) */
    void showInlineValues();
    /** The selection, if it's on one line, or the expression at the caret (p->next.x) */
    std::string expressionAtCaret(const EditorTab& tab) const;
    void addWatch(const std::string& expression);
    void editWatch(int index);
    /** Asks for a new value for the variable at [path] and sets it */
    void setValue(const std::string& path);
    /** Hover while paused: the value of the expression under the mouse */
    bool debugHover(EditorTab& tab, std::size_t offset, std::function<void(const std::string&)> show);
    /** The Evaluate Expression dialog (Alt+F8) */
    void evaluateExpression();
    /** The debugger stopped somewhere, or moved on: open the place and mark it */
    void showExecutionPoint();
    bool testsRenderPending_ = false;
    /** The configure the tests were last listed after */
    int testsListedAfter_ = -1;
    /** Redraws the Tests window after this frame's changes */
    void showTests();
    /** Saves the files and runs [names] (empty: all), showing the Tests window */
    void startTests(const std::vector<std::string>& names);
    /** Opens a build's or a run's problem at its line */
    void openProblem(const BuildProblem& problem);
    /** Saves the files and runs the chosen configuration, showing the Run window */
    void startRun();
    void editRunConfigurations();
    void showToolchains();
    /** Saves the files and builds, showing the Build window */
    void startBuild(BuildAction action, std::optional<std::string> target = std::nullopt);
    void openBuildTargetMenu(Rml::Element* anchor);
    void openJavaRunMenu(Rml::Element* anchor);
    std::string javaRunLabel(const JavaRunChoice& choice) const;
    /** The top bar's build target and Build button */
    void showBuildTarget();
    std::unique_ptr<Annotations> annotations_;
    bool serverStatusChanged_ = false;
    // Places to go back and forward to: (file, offset)
    std::vector<std::pair<std::filesystem::path, std::size_t>> navigationBack_, navigationForward_;
    // The tab whose outline is wanted, and whether Structure was showing then
    const EditorTab* outlineTab_ = nullptr;
    const Syntax* outlineSyntax_ = nullptr;
    bool outlineShown_ = false;
    // Notifications, newest first, and whether the window has seen the newest
    std::vector<std::pair<std::string, std::string>> notes_;
    std::string projectView_ = "Project";
    std::string shownOpenFiles_;
    std::string shownCrumbs_;
    std::string shownProgress_;
    Rml::ObserverPtr<Rml::Element> focusedIsland_;
    bool windowFocused_ = true;
    std::chrono::steady_clock::time_point autosavedEdit_{};
    int autosaveTimer_ = 0;

    std::filesystem::path root_;
    std::filesystem::path sessionFile_;
    std::vector<std::string> recentFiles_;
    std::unique_ptr<FileWatcher> watcher_;
    FileIndex index_;
    std::vector<std::string> excludePatterns_;

    std::vector<Jdk> jdks_;
    // JDKs CodeMan downloads (JdkManager.cpp)
    /** Every JDK: findJdks's, the downloaded ones and the app's own */
    std::vector<Jdk> findAllJdks() const;
    /** Something needs Java [minimum] or newer (0: any JDK) and there's none: tools.download says what happens */
    void needJdk(int minimum);
    void chooseJdkDistribution();
    void chooseJdkVersion(const JdkDistribution& distribution, std::vector<JdkPackage> packages);
    /** Runs [work] on jdkListThread_ (a list from the Disco API), then [done] with its text or error on this thread */
    void fetchJdkList(const std::string& url, std::function<void(const std::optional<std::string>&, const std::string&)> done);
    void finishJdkDownload(const JdkInstallResult& result, const std::string& label, bool forProject, bool automatic);
    std::thread jdkThread_;
    std::thread jdkListThread_;
    std::shared_ptr<std::atomic<bool>> jdkCancel_;
    std::shared_ptr<std::atomic<bool>> jdkListCancel_;
    /** "Downloading Temurin 21: 40%" while it is */
    std::string jdkProgress_;
    /** An automatic download failed or was cancelled: not tried again on its own */
    bool jdkDownloadFailed_ = false;
    // Gradle and Maven CodeMan downloads, for a build with no wrapper (JdkManager.cpp)
    /** "Gradle 9.9.3 (135 MB)" for the project's build, if it needs one and one can be downloaded; else empty */
    std::string buildToolOffer() const;
    /** The build has no wrapper and there's no Gradle or Maven: tools.download says what happens */
    void needBuildTool();
    std::thread buildToolThread_;
    std::shared_ptr<std::atomic<bool>> buildToolCancel_;
    /** "Downloading Gradle 9.9.3: 40%" while it is */
    std::string buildToolProgress_;
    bool buildToolDownloadFailed_ = false;
    // New projects (NewProjectDialog.cpp)
    std::filesystem::path defaultProjectLocation() const;
    /** Runs Gradle or Maven to add the new project's wrapper, if both it and a JDK are there; else waits */
    void makeWrapperWhenReady();
    std::optional<NewProject> pendingWrapper_;
    tmui::Dialog newProjectDialog_;
    std::thread wrapperThread_;
    std::shared_ptr<std::atomic<bool>> wrapperCancel_;
    // Update checks (UpdateCheck.cpp)
    void finishUpdateCheck(const std::optional<std::string>& text, const std::string& error, bool asked);
    std::thread updateThread_;
    std::shared_ptr<std::atomic<bool>> updateCancel_;
    std::string updateUrl_;
    bool updateAllowFile_ = false;
    std::optional<Release> availableUpdate_;
    std::string discoBase_ = disco::defaultBase();
    bool discoAllowFile_ = false;
    bool projectTrusted_ = false;
    // Gradle and Maven
    std::unique_ptr<JavaBuildView> javaBuildView_;
    JavaBuild javaBuild_;
    std::vector<GradleTask> gradleTasks_;
    std::unique_ptr<ProcessRunner> taskRunner_;
    std::string taskOutput_;
    std::string tasksError_;
    bool tasksLoading_ = false;
    /** The module the window shows; empty: the whole build */
    std::string javaModule_;
    /** What the top bar's Run runs; an empty name: nothing chosen yet */
    JavaRunChoice javaRun_;
    /** gradlew/mvnw, else gradle.path or maven.path from the user's settings, else gradle or mvn on PATH */
    std::string javaBuildProgram() const;
    /** JAVA_HOME: the JDK for the release the build asks for */
    std::vector<std::pair<std::string, std::string>> javaBuildEnvironment() const;
    void renderJavaBuild();
    void loadGradleTasks();
    // JDT LS's state when last looked at: a finished import asks for the main classes again
    bool jdtlsReady_ = false;
    bool jdtlsBusy_ = false;
    /** A Java configuration's launch: compiled, then its classpath and java (and, to debug, a java-debug port) */
    struct JavaLaunch {
        std::string java;
        std::vector<std::string> classPaths, modulePaths;
    };
    void prepareJavaLaunch(const RunConfiguration& config, std::function<void(JavaLaunch, std::string why)> done);
    /** [config] runs through kotlin-lsp: it's Kotlin, or Java in a project with Kotlin (which JDT LS can't compile) */
    bool throughKotlin(const RunConfiguration& config) const { return config.kotlin() || (config.java() && hasKotlin_); }
    /** kotlin-lsp's debugger's port and the launch arguments for [config] ([debug] false: noDebug) */
    void prepareKotlinLaunch(const RunConfiguration& config, bool debug, std::function<void(int port, nlohmann::json launch, std::string why)> done);
    /**
     * The init script JDT LS's Gradle import is given (see gradleKotlinClassesScript), in CodeMan's data folder and
     * rewritten unless it's exactly CodeMan's; empty if it can't be (written, or a path without spaces)
     */
    std::filesystem::path kotlinClassesScript();
    bool hasKotlin_ = false;
    /** Commands waiting for kotlin-lsp to be ready: to send them, or to say why they can't be */
    struct KotlinWaiting {
        std::function<void()> retry;
        std::function<void(const std::string&)> fail;
    };
    std::vector<KotlinWaiting> kotlinWaiting_;
    void kotlinStatusChanged();
    void startJavaDebug(const RunConfiguration& config);
    /** A Gradle or Maven test run waits to be read: the reports written since it started */
    bool javaTestsPending_ = false;
    std::filesystem::file_time_type javaTestsSince_{};
    /** Reads the JUnit reports the last run wrote into the Tests window */
    void readJavaTestResults();
    std::filesystem::path projectJdk_;
    // The project's symbols, found on a thread of their own after each scan
    SymbolIndex symbols_;
    std::thread symbolThread_;
    bool symbolsBuilding_ = false;
    bool rebuildSymbols_ = false;
    std::shared_ptr<std::atomic<bool>> symbolCancel_ = std::make_shared<std::atomic<bool>>(false);
    void buildSymbols();
    std::vector<QuickItem> symbolItems(const std::string& query, bool classes, std::size_t count, bool withServers);
    /** A language server's workspace/symbol answer for [lspQuery_] */
    struct ServerSymbol {
        std::string name, kind, container;
        std::filesystem::path path;
        std::size_t line = 0;
    };
    std::string lspQuery_;
    std::vector<ServerSymbol> lspSymbols_;
    std::vector<std::pair<std::string, int>> lspRequests_; // server id, request id
    void askServersForSymbols(const std::string& query);
    // Recent Locations, newest first
    std::vector<RecentLocation> recentLocations_;
    std::filesystem::path lastPlace_;
    std::size_t lastPlaceLine_ = 0;
    void recordLocation(const std::filesystem::path& path, std::size_t line, bool changed);
    void trackLocation();
    std::thread scanThread_;
    bool scanning_ = false;
    bool rescan_ = false;
    int generation_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);

    // Scroll positions to restore once the editors have been laid out
    std::vector<std::pair<std::filesystem::path, float>> pendingScroll_;
    std::string statusText_;
    std::string shownTitle_;
    std::vector<std::pair<Rml::Element*, std::string>> shownStatus_;
    std::string themeKey_;
};

} // namespace cm
