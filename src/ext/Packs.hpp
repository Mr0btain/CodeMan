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
    std::string pack;
};

struct PackInfo {
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    /** "built in", or the pack's folder */
    std::string source;
    std::vector<std::string> languages;
};

class PackRegistry {
public:
    /** Reads [path] relative to a pack's folder; nullopt if it isn't there */
    using Reader = std::function<std::optional<std::string>(const std::string& path)>;

    /** The packs built into CodeMan */
    void addBuiltin();
    /** Each folder in [dir] that has a codeman-extension.json. A missing [dir] is fine */
    void addFolder(const std::filesystem::path& dir);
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

    const std::vector<PackInfo>& packs() const { return packs_; }
    /** What went wrong loading packs, one line each */
    const std::vector<std::string>& errors() const { return errors_; }

private:
    // Pointers stay valid: a replaced language is overwritten in place
    std::vector<std::unique_ptr<LanguageDef>> languages_;
    std::vector<std::unique_ptr<LanguageServerDef>> servers_;
    std::vector<PackInfo> packs_;
    std::vector<std::string> errors_;
    std::vector<std::filesystem::path> folders_;
};

/** The registry the app uses. It has the built-in packs from the start; the app adds the user's */
PackRegistry& packRegistry();

/** Where [def]'s program is: [configured] if set, else found on PATH or in its search paths. Empty if nowhere */
std::string findServerProgram(const LanguageServerDef& def, const std::string& configured = {});

/** A grammar built into CodeMan, by name ("cpp", "cmake"), or null */
const TSLanguage* builtinGrammar(const std::string& name);

} // namespace cm
