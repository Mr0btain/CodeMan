#pragma once

// The language servers for the open project. Packs name the servers and the languages they serve (clangd for C++).
// A server starts when the first file it serves opens. The open tabs are kept in sync with it: open, each change,
// save and close. It reports diagnostics, progress, and when it stops, and it can be restarted.
//
// Everything here runs on the UI thread: the clients' handlers post their work to it.

#include "lsp/LspClient.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

struct EditorTab;
struct LanguageServerDef;
struct TextChange;
class Settings;

class LanguageServers {
public:
    enum class State { Missing, Downloading, Starting, Ready, Stopped, Crashed };

    struct Status {
        std::string id;
        std::string name;
        State state = State::Stopped;
        /** The program, or what to do when it's missing */
        std::string detail;
        /** Its current work ("Indexing 40%"), or empty */
        std::string progress;
        int openFiles = 0;
        /** What it was started with */
        std::vector<std::string> command;
    };

    LanguageServers(tmui::App& app, Settings& settings);
    ~LanguageServers();

    /** A project opened (or closed, with an empty path): every server stops */
    void setRoot(const std::filesystem::path& root);

    // Following the tabs
    void opened(EditorTab& tab);
    void closing(EditorTab& tab);
    void renamed(EditorTab& tab, const std::filesystem::path& from);
    void changed(EditorTab& tab, const TextChange& change);
    void reset(EditorTab& tab);
    void saved(EditorTab& tab);
    /** Sends the changes gathered since the last flush; call once a frame (requests flush first themselves) */
    void flush();

    void restart(const std::string& id);
    void stop(const std::string& id);
    /**
     * Stops [id] and lets go of it and its documents, as its definition is about to change or go (a code
     * extension's server). Open files of its languages get a server again with opened()
     */
    void forget(const std::string& id);
    /** The ids of the servers it has, running or not */
    std::vector<std::string> ids() const;
    /**
     * The folder with the build's compile_commands.json (empty: none). Servers that take one (the pack's
     * compileCommandsArgument) restart with it when it changes
     */
    void setCompileCommandsDir(const std::filesystem::path& dir);
    const std::filesystem::path& compileCommandsDir() const { return compileCommandsDir_; }
    /**
     * The project's folder in CodeMan's data folder: a server's own state goes in it ("{data}" is
     * <folder>/lsp-<id>), never in the project
     */
    void setStateFolder(const std::filesystem::path& folder) { stateFolder_ = folder; }
    /**
     * Whether the project is trusted. Until it is, servers get their pack's untrustedSettings (JDT LS doesn't import
     * a Gradle or Maven build, which would run its scripts); running ones start again when it changes
     */
    void setTrusted(bool trusted);
    /** The user's settings changed: a server whose lsp.<id>.path, .java or .args did starts again */
    void settingsChanged();
    bool trusted() const { return trusted_; }
    /** The java to run a server that needs Java [minimum] or newer on; empty if there's none */
    std::function<std::string(int minimum)> javaFor;
    /** The project's JDK's folder, for "{jdk}"; empty if there's none */
    std::function<std::string()> jdkHome;
    /**
     * A server needs a JDK and there's none: Java [minimum] or newer to run on (JDT LS), or 0 for any, as the
     * project's (kotlin-lsp's JAVA_HOME). CodeMan can download one, then restartMissing()
     */
    std::function<void(int minimum)> onNeedJava;
    /** Starts again the servers that couldn't start for want of a program or a JDK, or started without the JDK */
    void restartMissing();
    /**
     * What a setting that's only "{name}" stands for, worked out when a server starts: "javaRuntimes" (the JDKs, as
     * JDT LS's java.configuration.runtimes), "javaSourcePaths" (the project's Java source folders)
     */
    std::map<std::string, std::function<nlohmann::json()>> values;

    /** What [id]'s download is ("clangd 23.1.0 (118 MB)"), if it's missing and the pack has one for this platform */
    std::string downloadable(const std::string& id) const;
    /** Downloads [id]'s pinned build; once it's installed, the server starts. Only ever when asked */
    void download(const std::string& id);
    void cancelDownload(const std::string& id);
    bool downloading(const std::string& id) const { return installs_.count(id) > 0; }

    /** The ready client for [tab]'s language, or null */
    LspClient* clientFor(const EditorTab& tab);
    /** The id of the server for [tab]'s language ("clangd"), or empty */
    std::string serverIdFor(const EditorTab& tab);
    /**
     * Starts [languageId]'s server if it isn't running, without a file of it open (to run a Kotlin program); false if
     * there's no project or no server for it, or it's turned off
     */
    bool ensureFor(const std::string& languageId);
    /** Files changed on disk (created, changed, deleted): each ready server hears of those it watches */
    void filesChanged(const std::vector<std::pair<std::filesystem::path, LspClient::FileChange>>& changes);
    /** The server's client by id if it's ready, or null: for requests that aren't about one open tab */
    LspClient* clientById(const std::string& id);
    /** The tab's document URI as its server knows it */
    static std::string uriOf(const EditorTab& tab);

    std::vector<Status> statuses() const;
    /** Diagnostics by file, from every server */
    const std::map<std::filesystem::path, std::vector<Diagnostic>>& diagnostics() const { return diagnostics_; }
    /** Whether a file's diagnostics count characters in UTF-8 (else UTF-16) */
    bool utf8(const std::filesystem::path& file) const;

    /** A file's diagnostics changed */
    std::function<void(const std::filesystem::path& file)> onDiagnostics;
    /** A server's state or progress changed */
    std::function<void()> onStatus;
    /** A server asks to change files (workspace/applyEdit); call [reply] once it's done. [utf8] is its encoding */
    std::function<void(const nlohmann::json& edit, bool utf8, LspClient::ApplyReply reply)> onApplyEdit;
    /** Something to tell the user */
    std::function<void(const std::string&)> onMessage;

private:
    struct Document {
        std::string uri;
        std::string languageId;
        std::vector<LspTextChange> pending;
    };
    struct Server {
        /** It started without the project's JDK it reads ("{jdk}"), there being none */
        bool withoutJdk = false;
        const LanguageServerDef* def = nullptr;
        std::unique_ptr<LspClient> client;
        State state = State::Stopped;
        std::string detail;
        std::vector<std::string> command;
        bool utf8 = false;
        std::map<EditorTab*, Document> documents;
        std::map<std::string, LspProgress> progress; // by token
        int crashes = 0;
        // Bumped on each start: handlers from an earlier process check it
        int generation = 0;
        // lsp.<id>.path, .java, .args and .bundles when it last started
        std::string launchSettings;
        // Plugins it was started with
        std::size_t bundles = 0;
    };

    Server* serverFor(const EditorTab& tab, bool create);
    void start(Server& server);
    void openDocument(Server& server, EditorTab& tab);
    void clearDiagnostics(Server& server);
    void status();

    tmui::App& app_;
    Settings& settings_;
    /** Every start of every server gets a new one, so a server added again by the same id ignores the old one's */
    int generations_ = 0;
    std::filesystem::path root_;
    std::filesystem::path compileCommandsDir_;
    std::filesystem::path stateFolder_;
    bool trusted_ = false;
    std::map<std::string, std::unique_ptr<Server>> servers_;
    std::map<std::filesystem::path, std::vector<Diagnostic>> diagnostics_;
    std::map<std::filesystem::path, std::string> diagnosticsServer_;
    // Downloads under way, by server id. Apart from servers_: closing the project doesn't end them
    struct Install {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
        std::string progress;
    };
    std::map<std::string, Install> installs_;
    /** Downloads that failed or were cancelled: not started again on their own until CodeMan restarts */
    std::set<std::string> downloadFailed_;
    void finishInstall(const std::string& id, bool ok, const std::string& program, const std::string& error);
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
