#pragma once

// Tier 1 packs: a folder with a codeman-extension.json manifest and query files, and no code (see extensions/README.md
// for the format). A pack adds languages: which files they're for, a tree-sitter grammar, highlight, fold and outline
// queries, and comment and bracket characters. Later phases add language servers, debug adapters and the rest.
//
// CodeMan's own packs (extensions/ in the repository) are built in. Folders under <data folder>/extensions load after
// them, and a language with the same id replaces the built-in one.

#include "editor/EditModel.hpp"
#include "syntax/Syntax.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cm {

struct LanguageDef {
    std::string id;
    /** What the status bar shows: "C++", "CMake" */
    std::string name;
    /** Lower case, with the dot: ".cpp" */
    std::vector<std::string> extensions;
    /** Whole file names, matched exactly: "CMakeLists.txt" */
    std::vector<std::string> filenames;
    LanguageConfig config;
    /** spec.language is null for a language without a grammar (or whose grammar didn't load) */
    LanguageSpec spec;
    /** The id of the pack it came from */
    std::string pack;
    /** The LSP languageId by extension, where it isn't [id] (".c" -> "c") */
    std::map<std::string, std::string> languageIds;

    /** The languageId to give a language server for [path] */
    std::string lspLanguageId(const std::filesystem::path& path) const;
};

/** A pinned build CodeMan can download for this platform (a manifest's "download"), for a server or a debugger */
struct PackDownload {
    std::string version;
    /**
     * The program inside the archive, without .exe ("clangd_23.1.0/bin/clangd"); on Windows, "windowsProgram" when
     * the pack gives one (a script: "gradle-9.9.3/bin/gradle.bat")
     */
    std::string program;
    std::string url;
    /** The archive's SHA-256, lower-case hex */
    std::string sha256;
    std::uint64_t size = 0;
};

/** A language server a pack names: how to find and start it, and the languages it serves */
struct LanguageServerDef {
    std::string id;
    std::string name;
    std::vector<std::string> languages;
    /** The program and its arguments; the program is looked for as below unless it's a path */
    std::vector<std::string> command;
    /** Program names to look for on PATH, in order ("clangd", "clangd-21", ...) */
    std::vector<std::string> find;
    /** Folders to look in after PATH, for this platform; a "*" in one matches any name, newest (last) first */
    std::vector<std::string> searchPaths;
    nlohmann::json initializationOptions;
    nlohmann::json settings = nlohmann::json::object();
    /** What to tell someone who doesn't have it */
    std::string install;
    /** An argument pointing the server at a compile_commands.json folder, with "{dir}" for it, or empty */
    std::string compileCommandsArgument;
    /**
     * Runs on Java (a jar, like JDT LS): the lowest Java feature release it runs on. The command's "{java}" is a JDK's
     * java of at least that, and the program found or downloaded is the jar ("{program}"). 0 for a native program
     */
    int java = 0;
    /**
     * Values for "{name}" in the command, by platform ("config": {"linux-arm64": "config_linux_arm", "linux":
     * "config_linux"}), resolved here: a key with an architecture wins over one without, and "any" comes last
     */
    std::map<std::string, std::string> vars;
    /**
     * Settings put over [settings] (and initializationOptions.settings) while the project isn't trusted: what the
     * server must not do in a folder from someone else (JDT LS importing a Gradle build runs its scripts)
     */
    nlohmann::json untrustedSettings;
    /**
     * Plugins the server loads (JDT LS's "bundles"): ids of the pack's debug adapters whose downloads are jars. The
     * installed ones go in initializationOptions.bundles; downloading the server downloads them too
     */
    std::vector<std::string> bundles;
    /**
     * Doesn't start until the project is trusted: a server that imports the build itself (kotlin-lsp runs Gradle),
     * with nothing that stops it
     */
    bool requiresTrust = false;
    /**
     * Environment variables for the server, with "{name}" filled in as in the command (kotlin-lsp's folders; "{jdk}"
     * is the project's JDK). One whose value comes out empty isn't set
     */
    std::map<std::string, std::string> environment;
    /** [vars] that differ while the project isn't trusted (JDT LS's syntax-only configuration) */
    std::map<std::string, std::string> untrustedVars;
    /** Arguments put right after the program while the project isn't trusted ("-Dsyntaxserver=true") */
    std::vector<std::string> untrustedArgs;
    /** A pinned build CodeMan can download for this platform (the manifest's "download"), if there is one */
    using Download = PackDownload;
    std::optional<Download> download;
    std::string pack;
};

/**
 * A debug adapter a pack offers to download, for when the system has none (the manifest's "debugAdapters"): the
 * cpp pack's CodeLLDB. Adapters on the system (gdb, lldb-dap) are found by the debugger itself
 */
struct DebugAdapterDef {
    std::string id;
    std::string name;
    std::vector<std::string> languages;
    std::optional<PackDownload> download;
    std::string pack;
};

/**
 * A build tool a pack offers to download, for a build with no wrapper when the system has none (the manifest's
 * "buildTools"): the java pack's Gradle and Maven
 */
struct BuildToolDef {
    std::string id;
    std::string name;
    std::optional<PackDownload> download;
    std::string pack;
};

/** A command a code extension declares in its manifest, so it's there (and in menus and the keymap) before it starts */
struct PackCommand {
    /** "<pack id>.<name>" */
    std::string id;
    std::string title;
    /** Its default shortcut ("Ctrl+Alt+H"), or empty */
    std::string key;
    /** The menu it's added to the end of ("code", "tools"...), or empty */
    std::string menu;
};

/** A tool window a code extension declares, so it's on its bar (and in the layout) before the extension starts */
struct PackToolWindow {
    /** "<pack id>.<name>" */
    std::string id;
    std::string title;
    /** A kit icon name ("tool"), or an SVG of the pack's: its full path, checked to be in the pack's folder */
    std::string icon;
    /** "left", "right" or "bottom" */
    std::string dock = "right";
};

struct PackInfo {
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    /** "built in", or the pack's folder */
    std::string source;
    std::vector<std::string> languages;
    /** Where it was loaded from; empty for a built-in pack */
    std::filesystem::path folder;
    /** A code extension (Tier 2): its WebAssembly component, relative to [folder] ("main"); empty for none */
    std::string main;
    /** Its commands, from the manifest's "commands" (only with a [main]) */
    std::vector<PackCommand> commands;
    /** What it asks to do beyond its sandbox ("process", "network"...), from the manifest's "permissions" */
    std::vector<std::string> permissions;
    /** Its tool windows, from the manifest's "toolWindows" (only with a [main]) */
    std::vector<PackToolWindow> toolWindows;
    /** Languages, servers or adapters: what CodeMan only takes in when it starts, and can't take out while it runs */
    bool needsRestart = false;
};

class PackRegistry {
public:
    /** Reads [path] relative to a pack's folder; nullopt if it isn't there */
    using Reader = std::function<std::optional<std::string>(const std::string& path)>;

    /** The packs built into CodeMan */
    void addBuiltin();
    /** Each folder in [dir] that has a codeman-extension.json. A missing [dir] is fine */
    void addFolder(const std::filesystem::path& dir);
    /** The same, leaving out the packs whose id [skip] says to (ones turned off) */
    void addFolder(const std::filesystem::path& dir, const std::function<bool(const std::string& id)>& skip);
    /**
     * One pack. [folder] is where a grammar library's path starts (empty for built-in packs). False, with the
     * reason in errors(), if the manifest is unusable; a language whose grammar or query fails still loads, without it
     */
    bool addPack(const std::string& manifest, const Reader& read, const std::string& source,
                 const std::filesystem::path& folder = {});

    /** The language for a file, by its whole name first, then its extension */
    const LanguageDef* forFile(const std::filesystem::path& path) const;
    const LanguageDef* language(const std::string& id) const;
    /** By the name the status bar shows */
    const LanguageDef* byName(const std::string& name) const;

    /** The server for a language, or null (the last pack added wins) */
    const LanguageServerDef* serverFor(const std::string& languageId) const;
    const LanguageServerDef* server(const std::string& id) const;
    /**
     * Adds a server at run time (a code extension's), after the packs' so it serves its languages in their place.
     * One with the same id goes first: whoever holds a pointer to it must have let go
     */
    const LanguageServerDef* addServer(LanguageServerDef def);
    /** Removes a server added with addServer; false if there's none */
    bool removeServer(const std::string& id);
    /** The debug adapters packs offer to download, and one by id */
    std::vector<const DebugAdapterDef*> debugAdapters() const;
    const DebugAdapterDef* debugAdapter(const std::string& id) const;
    /** The build tools packs offer to download, and one by id */
    std::vector<const BuildToolDef*> buildTools() const;
    const BuildToolDef* buildTool(const std::string& id) const;

    const std::vector<PackInfo>& packs() const { return packs_; }
    /** What went wrong loading packs, one line each */
    const std::vector<std::string>& errors() const { return errors_; }
    /** What went wrong loading the pack from [source] (its folder), one line each */
    std::vector<std::string> problems(const std::string& source) const;
    /** The sources (folders) of packs that failed to load at all, with no PackInfo */
    std::vector<std::string> failedSources() const;

    /**
     * Loads the one pack in [folder] while CodeMan runs. A code extension already loaded with its id is replaced;
     * packs with languages, servers or adapters wait for a restart. False with the reason in errors()
     */
    bool addPackFolder(const std::filesystem::path& folder);
    /** Forgets the code extension [id] (not a pack with languages, which stay until a restart) */
    bool removeCodePack(const std::string& id);

private:
    // Pointers stay valid: a replaced language is overwritten in place
    std::vector<std::unique_ptr<LanguageDef>> languages_;
    std::vector<std::unique_ptr<LanguageServerDef>> servers_;
    std::vector<std::unique_ptr<DebugAdapterDef>> debugAdapters_;
    std::vector<std::unique_ptr<BuildToolDef>> buildTools_;
    std::vector<PackInfo> packs_;
    std::vector<std::string> errors_;
    /** errors_'s sources, one each */
    std::vector<std::string> errorSources_;
    std::vector<std::filesystem::path> folders_;
    void error(const std::string& source, const std::string& text);
};

/** The registry the app uses. It has the built-in packs from the start; the app adds the user's */
PackRegistry& packRegistry();

/**
 * Where [def]'s program is: [configured] if set, else found on PATH, in its search paths, or downloaded (in the
 * install folder). Empty if nowhere
 */
std::string findServerProgram(const LanguageServerDef& def, const std::string& configured = {});

/** Where downloaded servers go: <data folder>/servers, set by the app. Empty: nothing is downloaded */
void setServerInstallRoot(const std::filesystem::path& root);
const std::filesystem::path& serverInstallRoot();
/**
 * Where tools shipped with the app are: <app>/tools (Contents/Resources/tools on macOS, <prefix>/lib/codeman/tools
 * when the executable is in a bin folder on Linux), laid out as the install
 * root is (<id>/<version>). Read-only: they're used, never written. Empty: none
 */
void setBundledToolsRoot(const std::filesystem::path& root);
const std::filesystem::path& bundledToolsRoot();
/** The bundled tools folder for an app whose executable is in [executableFolder] */
std::filesystem::path defaultBundledToolsRoot(const std::filesystem::path& executableFolder);
/** The folder [def]'s download is installed in (<root>/<id>/<version>), or empty if it has none */
std::filesystem::path serverInstallFolder(const LanguageServerDef& def);
/** The downloaded program for [def], if it's been installed (or is bundled with the app); else empty */
std::string installedServerProgram(const LanguageServerDef& def);
/** The same for any download, by the id it's installed under: debug adapters go beside the servers */
std::filesystem::path installFolder(const std::string& id, const std::optional<PackDownload>& download);
std::string installedProgram(const std::string& id, const std::optional<PackDownload>& download);
/** This platform as download keys name it, most specific first: {"linux-x86_64", "linux"} */
std::vector<std::string> platformKeys();

/** A grammar built into CodeMan, by name ("cpp", "cmake"), or null */
const TSLanguage* builtinGrammar(const std::string& name);

} // namespace cm
