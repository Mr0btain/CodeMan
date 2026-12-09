#include "Packs.hpp"

#include "core/Process.hpp"
#include "core/Settings.hpp"
#include "core/Zip.hpp"
#include "syntax/WasmGrammars.hpp"

#include <nlohmann/json.hpp>
#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern "C" {
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_cmake();
const TSLanguage* tree_sitter_java();
const TSLanguage* tree_sitter_kotlin();

// The built-in packs, from cm_embed_tree (cmake/EmbedText.cmake)
struct CmEmbeddedFile {
    const char* path;
    const char* data;
    unsigned long size;
};
extern const CmEmbeddedFile cm_tree_packs[];
}

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

std::optional<std::string> readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

/** A grammar from a shared library. Libraries stay loaded: their languages live as long as the app */
const TSLanguage* loadLibraryGrammar(const fs::path& library, const std::string& symbol, std::string& error)
{
    using Entry = const TSLanguage* (*)();
#ifdef _WIN32
    HMODULE module = LoadLibraryW(library.wstring().c_str());
    if (!module) {
        error = "couldn't load " + library.string();
        return nullptr;
    }
    auto entry = reinterpret_cast<Entry>(reinterpret_cast<void*>(GetProcAddress(module, symbol.c_str())));
#else
    void* module = dlopen(library.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        const char* why = dlerror();
        error = "couldn't load " + library.string() + (why ? std::string(": ") + why : "");
        return nullptr;
    }
    auto entry = reinterpret_cast<Entry>(dlsym(module, symbol.c_str()));
#endif
    if (!entry) {
        error = library.string() + " has no " + symbol;
        return nullptr;
    }
    return entry();
}

/** One query file's place in the text of its kind's files joined */
struct QueryPart {
    std::string path;
    std::size_t start = 0;
};

/**
 * Why [source] doesn't compile for [language], with the file, line and column, or empty if it does. Only for packs
 * from a folder: the built-in ones are checked by tests, and compiling them all again would slow every start
 */
std::string queryError(const TSLanguage* language, const std::string& source, const std::vector<QueryPart>& parts)
{
    std::uint32_t offset = 0;
    TSQueryError error = TSQueryErrorNone;
    TSQuery* query = ts_query_new(language, source.data(), std::uint32_t(source.size()), &offset, &error);
    if (query) {
        ts_query_delete(query);
        return {};
    }
    const char* what = error == TSQueryErrorSyntax      ? "a syntax error"
                       : error == TSQueryErrorNodeType  ? "a node type the grammar doesn't have"
                       : error == TSQueryErrorField     ? "a field the grammar doesn't have"
                       : error == TSQueryErrorCapture   ? "a capture that isn't in the pattern"
                       : error == TSQueryErrorStructure ? "a pattern the grammar can't match"
                                                        : "an error";
    const QueryPart* part = nullptr;
    for (const QueryPart& p : parts)
        if (p.start <= offset)
            part = &p;
    if (!part)
        return what;
    std::size_t line = 1;
    std::size_t lineStart = part->start;
    for (std::size_t i = part->start; i < offset && i < source.size(); ++i)
        if (source[i] == '\n') {
            ++line;
            lineStart = i + 1;
        }
    std::size_t end = offset;
    while (end < source.size() && end - offset < 40 && source[end] != '\n')
        ++end;
    while (end > offset && end < source.size() && (static_cast<unsigned char>(source[end]) & 0xC0) == 0x80)
        --end; // not in the middle of a character
    return part->path + ":" + std::to_string(line) + ":" + std::to_string(offset - lineStart + 1) + ": " + what +
           (end > offset ? ", at \"" + source.substr(offset, end - offset) + "\"" : std::string());
}

std::vector<std::string> stringList(const Json& value)
{
    std::vector<std::string> out;
    if (value.is_string())
        out.push_back(value.get<std::string>());
    else if (value.is_array())
        for (const Json& item : value)
            if (item.is_string())
                out.push_back(item.get<std::string>());
    return out;
}

/**
 * A server's "download", for this platform: {"version", "program", "files": {"linux-x86_64": {"url", "sha256",
 * "size"}, "macos": {...}}}. A platform key with an architecture wins over one without. Nothing if there's no build
 * for this platform; [fail] hears what's wrong with a broken entry
 */
std::optional<PackDownload> parseDownload(const Json& entry, const std::string& id,
                                          const std::function<void(const std::string&)>& fail,
                                          const std::string& what = "language server")
{
    if (entry.is_null())
        return std::nullopt;
    auto broken = [&](const std::string& why) {
        fail(what + " " + id + "'s download " + why);
        return std::nullopt;
    };
    if (!entry.is_object())
        return broken("isn't an object");
    PackDownload d;
    d.version = entry.value("version", std::string());
    d.program = entry.value("program", std::string());
    const bool plainVersion = !d.version.empty() && d.version.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz"
                                                                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ.-_+") == std::string::npos;
    if (!plainVersion || d.version.find("..") != std::string::npos)
        return broken("needs a \"version\" of letters, digits, dots and dashes");
    if (!safeZipName(d.program) || d.program.back() == '/')
        return broken("needs a \"program\" inside the archive");
    if (entry.contains("windowsProgram")) {
        const std::string windows = entry.value("windowsProgram", std::string());
        if (!safeZipName(windows) || windows.back() == '/')
            return broken("needs a \"windowsProgram\" inside the archive");
#ifdef _WIN32
        d.program = windows;
#endif
    }
    const Json files = entry.value("files", Json::object());
    if (!files.is_object())
        return broken("needs \"files\" by platform");
    for (const std::string& key : platformKeys()) {
        const Json file = files.value(key, Json());
        if (!file.is_object())
            continue;
        d.url = file.value("url", std::string());
        d.sha256 = file.value("sha256", std::string());
        const Json size = file.value("size", Json());
        d.size = size.is_number_unsigned() ? size.get<std::uint64_t>() : 0;
        std::transform(d.sha256.begin(), d.sha256.end(), d.sha256.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (d.url.rfind("https://", 0) != 0 && d.url.rfind("file://", 0) != 0)
            return broken("for " + key + " needs an https URL");
        if (d.sha256.size() != 64 || d.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
            return broken("for " + key + " needs its \"sha256\"");
        return d;
    }
    return std::nullopt;
}

} // namespace

const TSLanguage* builtinGrammar(const std::string& name)
{
    if (name == "cpp")
        return tree_sitter_cpp();
    if (name == "cmake")
        return tree_sitter_cmake();
    if (name == "java")
        return tree_sitter_java();
    if (name == "kotlin")
        return tree_sitter_kotlin();
    return nullptr;
}

void PackRegistry::addBuiltin()
{
    // Group the embedded files by their top folder: one pack each
    std::map<std::string, std::map<std::string, std::string>> byPack;
    for (const CmEmbeddedFile* file = cm_tree_packs; file->path; ++file) {
        const std::string path = file->path;
        const std::size_t slash = path.find('/');
        if (slash == std::string::npos)
            continue; // README.md and the like
        byPack[path.substr(0, slash)][path.substr(slash + 1)] = std::string(file->data, file->size);
    }
    for (const auto& [name, files] : byPack) {
        const auto manifest = files.find("codeman-extension.json");
        if (manifest == files.end())
            continue;
        addPack(manifest->second,
                [&files](const std::string& path) -> std::optional<std::string> {
                    const auto it = files.find(path);
                    return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
                },
                "built in");
    }
}

void PackRegistry::addFolder(const fs::path& dir)
{
    addFolder(dir, {});
}

void PackRegistry::addFolder(const fs::path& dir, const std::function<bool(const std::string& id)>& skip)
{
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    // Once per folder: the workbench can be made again in one run
    const fs::path key = fs::weakly_canonical(dir, ec);
    if (std::find(folders_.begin(), folders_.end(), key) != folders_.end())
        return;
    folders_.push_back(key);
    std::vector<fs::path> folders;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir, ec)) {
        // Not hidden ones: the installer's half-done and on-their-way-out packs
        const std::string name = entry.path().filename().string();
        if (!name.empty() && name[0] != '.' && entry.is_directory(ec) &&
            fs::exists(entry.path() / "codeman-extension.json", ec))
            folders.push_back(entry.path());
    }
    std::sort(folders.begin(), folders.end());
    for (const fs::path& folder : folders) {
        const auto manifest = readFile(folder / "codeman-extension.json");
        if (!manifest)
            continue;
        if (skip) {
            const Json parsed = parseJsonc(*manifest);
            if (parsed.is_object() && parsed.contains("id") && parsed["id"].is_string() &&
                skip(parsed["id"].get<std::string>()))
                continue;
        }
        addPack(*manifest, [folder](const std::string& path) { return readFile(folder / fs::path(path)); },
                folder.string(), folder);
    }
}

bool PackRegistry::addPack(const std::string& manifestText, const Reader& read, const std::string& source,
                           const fs::path& folder)
{
    std::string problem;
    const Json manifest = parseJsonc(manifestText, &problem);
    if (!problem.empty()) {
        error(source, source + ": codeman-extension.json isn't valid JSON (" + problem + ")");
        return false;
    }
    if (!manifest.is_object() || !manifest.contains("id") || !manifest["id"].is_string()) {
        error(source, source + ": codeman-extension.json needs an \"id\"");
        return false;
    }
    PackInfo info;
    info.id = manifest["id"].get<std::string>();
    info.name = manifest.value("name", info.id);
    info.version = manifest.value("version", std::string());
    info.description = manifest.value("description", std::string());
    info.source = source;
    info.folder = folder;
    auto fail = [&](const std::string& what) { error(source, info.id + " (" + source + "): " + what); };
    if (manifest.contains("main")) {
        // A path in the pack's own folder, to a .wasm
        const Json& main = manifest["main"];
        const fs::path path = main.is_string() ? fs::path(main.get<std::string>()) : fs::path();
        const bool inside = !path.empty() && path.is_relative() && !path.has_root_name() &&
                            std::none_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
        if (folder.empty())
            fail("\"main\" is only for packs in a folder");
        else if (!inside || path.extension() != ".wasm")
            fail("\"main\" must be a .wasm file in the pack's folder");
        else
            info.main = path.generic_string();
    }
    if (const Json commands = manifest.value("commands", Json()); !commands.is_null()) {
        if (info.main.empty())
            fail("\"commands\" need a \"main\" to run them");
        else if (!commands.is_array())
            fail("\"commands\" must be a list");
        else
            for (const Json& entry : commands) {
                if (!entry.is_object() || !entry.value("id", Json()).is_string() ||
                    !entry.value("title", Json()).is_string()) {
                    fail("a command needs an \"id\" and a \"title\"");
                    continue;
                }
                PackCommand command{entry["id"].get<std::string>(), entry["title"].get<std::string>(),
                                    entry.value("key", std::string()), entry.value("menu", std::string())};
                const std::string prefix = info.id + ".";
                if (command.id.size() <= prefix.size() || command.id.compare(0, prefix.size(), prefix) != 0)
                    fail("command " + command.id + ": its id must start with \"" + prefix + "\"");
                else if (command.title.empty())
                    fail("command " + command.id + " needs a title");
                else
                    info.commands.push_back(std::move(command));
            }
    }
    if (const Json windows = manifest.value("toolWindows", Json()); !windows.is_null()) {
        if (info.main.empty())
            fail("\"toolWindows\" need a \"main\" to fill them");
        else if (!windows.is_array())
            fail("\"toolWindows\" must be a list");
        else
            for (const Json& entry : windows) {
                if (!entry.is_object() || !entry.value("id", Json()).is_string() ||
                    !entry.value("title", Json()).is_string()) {
                    fail("a tool window needs an \"id\" and a \"title\"");
                    continue;
                }
                PackToolWindow window{entry["id"].get<std::string>(), entry["title"].get<std::string>(),
                                      entry.value("icon", std::string("tool")), entry.value("dock", std::string("right"))};
                const std::string prefix = info.id + ".";
                const fs::path icon(window.icon);
                const bool kitIcon = !window.icon.empty() && std::all_of(window.icon.begin(), window.icon.end(), [](unsigned char c) {
                                         return std::islower(c) || std::isdigit(c) || c == '-';
                                     });
                if (window.id.size() <= prefix.size() || window.id.compare(0, prefix.size(), prefix) != 0)
                    fail("tool window " + window.id + ": its id must start with \"" + prefix + "\"");
                else if (window.title.empty())
                    fail("tool window " + window.id + " needs a title");
                else if (window.dock != "left" && window.dock != "right" && window.dock != "bottom")
                    fail("tool window " + window.id + ": dock is left, right or bottom");
                else if (!kitIcon && (folder.empty() || icon.is_absolute() || icon.extension() != ".svg" ||
                                      std::any_of(icon.begin(), icon.end(), [](const fs::path& p) { return p == ".."; })))
                    fail("tool window " + window.id + ": its icon is a kit icon's name, or an .svg in the pack");
                else {
                    if (!kitIcon)
                        window.icon = (folder / icon).lexically_normal().generic_string();
                    info.toolWindows.push_back(std::move(window));
                }
            }
    }
    if (const Json permissions = manifest.value("permissions", Json()); !permissions.is_null()) {
        static const std::set<std::string> known = {"files", "process", "network", "commands"};
        if (info.main.empty())
            fail("\"permissions\" are for a \"main\"");
        else if (!permissions.is_array())
            fail("\"permissions\" must be a list");
        else
            for (const Json& entry : permissions) {
                if (!entry.is_string() || !known.count(entry.get<std::string>()))
                    fail("there's no permission " + entry.dump() + ": they're files, process, network and commands");
                else if (std::find(info.permissions.begin(), info.permissions.end(), entry.get<std::string>()) ==
                         info.permissions.end())
                    info.permissions.push_back(entry.get<std::string>());
            }
    }

    const Json languages = manifest.value("languages", Json::array());
    for (const Json& entry : languages.is_array() ? languages : Json::array()) try {
        if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string()) {
            fail("a language needs an \"id\"");
            continue;
        }
        LanguageDef def;
        def.id = entry["id"].get<std::string>();
        def.name = entry.value("name", def.id);
        def.pack = info.id;
        for (const std::string& ext : stringList(entry.value("extensions", Json::array())))
            def.extensions.push_back(lower(ext.empty() || ext[0] == '.' ? ext : "." + ext));
        def.filenames = stringList(entry.value("filenames", Json::array()));
        def.config.lineComment = entry.value("lineComment", std::string());
        const std::vector<std::string> block = stringList(entry.value("blockComment", Json::array()));
        if (block.size() == 2) {
            def.config.blockCommentStart = block[0];
            def.config.blockCommentEnd = block[1];
        }
        def.config.brackets = entry.value("brackets", def.config.brackets);
        def.config.quotes = entry.value("quotes", def.config.quotes);
        if (entry.contains("languageIds") && entry["languageIds"].is_object())
            for (const auto& [ext, languageId] : entry["languageIds"].items())
                if (languageId.is_string())
                    def.languageIds[lower(ext)] = languageId.get<std::string>();

        // The grammar
        def.spec.id = def.id;
        const Json grammar = entry.value("grammar", Json());
        if (grammar.is_string()) {
            const std::string name = grammar.get<std::string>();
            if (name.rfind("builtin:", 0) == 0)
                def.spec.language = builtinGrammar(name.substr(8));
            if (!def.spec.language)
                fail("no built-in grammar \"" + name + "\"");
        } else if (grammar.is_object() && grammar.contains("wasm")) {
            // A grammar built to WebAssembly, in the pack's own folder
            const Json& wasm = grammar["wasm"];
            const fs::path path = wasm.is_string() ? fs::path(wasm.get<std::string>()) : fs::path();
            const bool inside = !path.empty() && path.is_relative() && !path.has_root_name() &&
                                std::none_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
            const std::string name = grammar.value("name", def.id);
            if (folder.empty()) {
                fail("a Wasm grammar needs a pack folder");
            } else if (!inside || path.extension() != ".wasm") {
                fail("\"wasm\" must be a .wasm file in the pack's folder");
            } else {
                std::string error;
                def.spec.language = loadWasmGrammar(folder / path, name, error);
                if (!def.spec.language)
                    fail(error);
            }
        } else if (grammar.is_object()) {
            const std::string library = grammar.value("library", std::string());
            const std::string symbol = grammar.value("symbol", "tree_sitter_" + def.id);
            if (folder.empty() || library.empty()) {
                fail("a grammar library needs a pack folder and a \"library\"");
            } else {
                std::string error;
                def.spec.language = loadLibraryGrammar(folder / fs::path(library), symbol, error);
                if (!def.spec.language)
                    fail(error);
            }
        }

        // Its queries, each kind from one or more files joined in order
        const Json queries = entry.value("queries", Json::object());
        auto query = [&](const char* kind) {
            std::string text;
            std::vector<QueryPart> parts;
            for (const std::string& path : stringList(queries.is_object() ? queries.value(kind, Json()) : Json())) {
                const auto file = read(path);
                if (!file) {
                    fail(std::string("no ") + kind + " query " + path);
                    continue;
                }
                parts.push_back({path, text.size()});
                text += *file;
                text += '\n';
            }
            if (def.spec.language && !folder.empty() && !text.empty()) {
                if (const std::string error = queryError(def.spec.language, text, parts); !error.empty()) {
                    fail(std::string("the ") + kind + " query doesn't compile: " + error);
                    text.clear(); // left out, as a missing one is
                }
            }
            return text;
        };
        def.spec.highlightsQuery = query("highlights");
        def.spec.foldsQuery = query("folds");
        def.spec.outlineQuery = query("outline");
        def.spec.indentsQuery = query("indents");
        if (def.spec.language && def.spec.highlightsQuery.empty())
            def.spec.language = nullptr; // a grammar without highlights isn't worth a parse

        info.languages.push_back(def.id);
        auto existing = std::find_if(languages_.begin(), languages_.end(),
                                     [&](const std::unique_ptr<LanguageDef>& l) { return l->id == def.id; });
        if (existing != languages_.end())
            **existing = std::move(def);
        else
            languages_.push_back(std::make_unique<LanguageDef>(std::move(def)));
    } catch (const Json::exception& e) {
        // A value of the wrong type ("extensions": 3): skip that language, keep the rest
        fail(std::string("a language's manifest entry: ") + e.what());
    }
    const Json servers = manifest.value("languageServers", Json::array());
    if (servers.is_array() && !servers.empty())
        info.needsRestart = true;
    for (const Json& entry : servers.is_array() ? servers : Json::array()) try {
        if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string()) {
            fail("a language server needs an \"id\"");
            continue;
        }
        LanguageServerDef def;
        def.id = entry["id"].get<std::string>();
        def.name = entry.value("name", def.id);
        def.pack = info.id;
        def.languages = stringList(entry.value("languages", Json::array()));
        def.command = stringList(entry.value("command", Json::array()));
        if (def.command.empty()) {
            fail("language server " + def.id + " needs a \"command\"");
            continue;
        }
        def.find = stringList(entry.value("find", Json::array()));
#if defined(_WIN32)
        const char* platform = "windows";
#elif defined(__APPLE__)
        const char* platform = "macos";
#else
        const char* platform = "linux";
#endif
        const Json paths = entry.value("searchPaths", Json::object());
        if (paths.is_object())
            def.searchPaths = stringList(paths.value(platform, Json::array()));
        def.initializationOptions = entry.value("initializationOptions", Json());
        def.settings = entry.value("settings", Json::object());
        def.install = entry.value("install", std::string());
        def.compileCommandsArgument = entry.value("compileCommandsArgument", std::string());
        def.java = entry.value("java", 0);
        def.untrustedSettings = entry.value("untrustedSettings", Json());
        auto readVars = [&](const char* field, std::map<std::string, std::string>& into) {
            const Json vars = entry.value(field, Json::object());
            if (!vars.is_object())
                return;
            for (const auto& [name, byPlatform] : vars.items()) {
                if (!byPlatform.is_object())
                    continue;
                for (const std::string& key : platformKeys())
                    if (const auto it = byPlatform.find(key); it != byPlatform.end() && it->is_string()) {
                        into[name] = it->get<std::string>();
                        break;
                    }
            }
        };
        readVars("vars", def.vars);
        readVars("untrustedVars", def.untrustedVars);
        def.untrustedArgs = stringList(entry.value("untrustedArgs", Json::array()));
        def.bundles = stringList(entry.value("bundles", Json::array()));
        def.requiresTrust = entry.value("requiresTrust", false);
        if (const Json env = entry.value("environment", Json::object()); env.is_object())
            for (const auto& [name, value] : env.items())
                if (value.is_string())
                    def.environment[name] = value.get<std::string>();
        def.download = parseDownload(entry.value("download", Json()), def.id, fail);
        auto existing = std::find_if(servers_.begin(), servers_.end(),
                                     [&](const std::unique_ptr<LanguageServerDef>& l) { return l->id == def.id; });
        if (existing != servers_.end())
            **existing = std::move(def);
        else
            servers_.push_back(std::make_unique<LanguageServerDef>(std::move(def)));
    } catch (const Json::exception& e) {
        fail(std::string("a language server's manifest entry: ") + e.what());
    }
    const Json adapters = manifest.value("debugAdapters", Json::array());
    if (adapters.is_array() && !adapters.empty())
        info.needsRestart = true;
    for (const Json& entry : adapters.is_array() ? adapters : Json::array()) try {
        if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string()) {
            fail("a debug adapter needs an \"id\"");
            continue;
        }
        DebugAdapterDef def;
        def.id = entry["id"].get<std::string>();
        def.name = entry.value("name", def.id);
        def.pack = info.id;
        def.languages = stringList(entry.value("languages", Json::array()));
        def.download = parseDownload(entry.value("download", Json()), def.id, fail, "debug adapter");
        auto existing = std::find_if(debugAdapters_.begin(), debugAdapters_.end(),
                                     [&](const std::unique_ptr<DebugAdapterDef>& a) { return a->id == def.id; });
        if (existing != debugAdapters_.end())
            **existing = std::move(def);
        else
            debugAdapters_.push_back(std::make_unique<DebugAdapterDef>(std::move(def)));
    } catch (const Json::exception& e) {
        fail(std::string("a debug adapter's manifest entry: ") + e.what());
    }
    const Json tools = manifest.value("buildTools", Json::array());
    if (tools.is_array() && !tools.empty())
        info.needsRestart = true;
    for (const Json& entry : tools.is_array() ? tools : Json::array()) try {
        if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string()) {
            fail("a build tool needs an \"id\"");
            continue;
        }
        BuildToolDef def;
        def.id = entry["id"].get<std::string>();
        def.name = entry.value("name", def.id);
        def.pack = info.id;
        def.download = parseDownload(entry.value("download", Json()), def.id, fail, "build tool");
        auto existing = std::find_if(buildTools_.begin(), buildTools_.end(),
                                     [&](const std::unique_ptr<BuildToolDef>& t) { return t->id == def.id; });
        if (existing != buildTools_.end())
            **existing = std::move(def);
        else
            buildTools_.push_back(std::make_unique<BuildToolDef>(std::move(def)));
    } catch (const Json::exception& e) {
        fail(std::string("a build tool's manifest entry: ") + e.what());
    }
    info.needsRestart = info.needsRestart || !info.languages.empty() ||
                        (manifest.value("languages", Json::array()).is_array() && !manifest.value("languages", Json::array()).empty());
    packs_.push_back(std::move(info));
    return true;
}

void PackRegistry::error(const std::string& source, const std::string& text)
{
    errors_.push_back(text);
    errorSources_.push_back(source);
}

std::vector<std::string> PackRegistry::problems(const std::string& source) const
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < errors_.size(); ++i)
        if (errorSources_[i] == source)
            out.push_back(errors_[i]);
    return out;
}

std::vector<std::string> PackRegistry::failedSources() const
{
    std::vector<std::string> out;
    for (const std::string& source : errorSources_)
        if (std::none_of(packs_.begin(), packs_.end(), [&](const PackInfo& p) { return p.source == source; }) &&
            std::find(out.begin(), out.end(), source) == out.end())
            out.push_back(source);
    return out;
}

bool PackRegistry::addPackFolder(const fs::path& folder)
{
    const auto manifest = readFile(folder / "codeman-extension.json");
    if (!manifest) {
        error(folder.string(), folder.string() + ": there's no codeman-extension.json");
        return false;
    }
    // Its old problems go: these are the new ones
    for (std::size_t i = errors_.size(); i-- > 0;)
        if (errorSources_[i] == folder.string()) {
            errors_.erase(errors_.begin() + std::ptrdiff_t(i));
            errorSources_.erase(errorSources_.begin() + std::ptrdiff_t(i));
        }
    std::string problem;
    const Json parsed = parseJsonc(*manifest, &problem);
    if (problem.empty() && parsed.is_object() && parsed.contains("id") && parsed["id"].is_string()) {
        const std::string id = parsed["id"].get<std::string>();
        const auto old = std::find_if(packs_.begin(), packs_.end(), [&](const PackInfo& p) { return p.id == id; });
        const bool declares = !parsed.value("languages", Json::array()).empty() ||
                              !parsed.value("languageServers", Json::array()).empty() ||
                              !parsed.value("debugAdapters", Json::array()).empty() ||
                              !parsed.value("buildTools", Json::array()).empty();
        if (declares || (old != packs_.end() && old->needsRestart)) {
            error(folder.string(), id + " (" + folder.string() + "): it has languages, servers or adapters, which take a restart");
            return false;
        }
        if (old != packs_.end())
            packs_.erase(old);
    }
    return addPack(*manifest, [folder](const std::string& path) { return readFile(folder / fs::path(path)); },
                   folder.string(), folder);
}

bool PackRegistry::removeCodePack(const std::string& id)
{
    const auto it = std::find_if(packs_.begin(), packs_.end(), [&](const PackInfo& p) { return p.id == id; });
    if (it == packs_.end() || it->needsRestart)
        return false;
    // Its problems go with it
    for (std::size_t i = errors_.size(); i-- > 0;)
        if (errorSources_[i] == it->source) {
            errors_.erase(errors_.begin() + std::ptrdiff_t(i));
            errorSources_.erase(errorSources_.begin() + std::ptrdiff_t(i));
        }
    packs_.erase(it);
    return true;
}

std::string LanguageDef::lspLanguageId(const fs::path& path) const
{
    const auto it = languageIds.find(lower(path.extension().string()));
    return it != languageIds.end() ? it->second : id;
}

const LanguageServerDef* PackRegistry::serverFor(const std::string& languageId) const
{
    for (auto it = servers_.rbegin(); it != servers_.rend(); ++it)
        if (std::find((*it)->languages.begin(), (*it)->languages.end(), languageId) != (*it)->languages.end())
            return it->get();
    return nullptr;
}

const LanguageServerDef* PackRegistry::addServer(LanguageServerDef def)
{
    removeServer(def.id);
    servers_.push_back(std::make_unique<LanguageServerDef>(std::move(def)));
    return servers_.back().get();
}

bool PackRegistry::removeServer(const std::string& id)
{
    const auto it = std::find_if(servers_.begin(), servers_.end(), [&](const auto& s) { return s->id == id; });
    if (it == servers_.end())
        return false;
    servers_.erase(it);
    return true;
}

const LanguageServerDef* PackRegistry::server(const std::string& id) const
{
    for (const auto& s : servers_)
        if (s->id == id)
            return s.get();
    return nullptr;
}

std::vector<const DebugAdapterDef*> PackRegistry::debugAdapters() const
{
    std::vector<const DebugAdapterDef*> out;
    for (const auto& a : debugAdapters_)
        out.push_back(a.get());
    return out;
}

const DebugAdapterDef* PackRegistry::debugAdapter(const std::string& id) const
{
    for (const auto& a : debugAdapters_)
        if (a->id == id)
            return a.get();
    return nullptr;
}

std::vector<const BuildToolDef*> PackRegistry::buildTools() const
{
    std::vector<const BuildToolDef*> out;
    for (const auto& t : buildTools_)
        out.push_back(t.get());
    return out;
}

const BuildToolDef* PackRegistry::buildTool(const std::string& id) const
{
    for (const auto& t : buildTools_)
        if (t->id == id)
            return t.get();
    return nullptr;
}

std::vector<std::string> platformKeys()
{
#if defined(_WIN32)
    const std::string os = "windows";
#elif defined(__APPLE__)
    const std::string os = "macos";
#else
    const std::string os = "linux";
#endif
    // "any": one build for every platform (a jar)
#if defined(__x86_64__) || defined(_M_X64)
    return {os + "-x86_64", os, "any"};
#elif defined(__aarch64__) || defined(_M_ARM64)
    return {os + "-arm64", os, "any"};
#else
    return {os, "any"};
#endif
}

namespace {

fs::path& installRoot()
{
    static fs::path root;
    return root;
}

#ifdef _WIN32
const char* const programSuffix = ".exe";
#else
const char* const programSuffix = "";
#endif

fs::path& bundledRoot()
{
    static fs::path root;
    return root;
}

} // namespace

void setBundledToolsRoot(const fs::path& root) { bundledRoot() = root; }

const fs::path& bundledToolsRoot() { return bundledRoot(); }

fs::path defaultBundledToolsRoot(const fs::path& executableFolder)
{
    if (executableFolder.empty())
        return {};
#ifdef __APPLE__
    // CodeMan.app/Contents/MacOS/codeman: the tools are resources
    if (executableFolder.filename() == "MacOS")
        return executableFolder.parent_path() / "Resources" / "tools";
#elif !defined(_WIN32)
    // Linux packages are laid out as /usr is (the .tar.gz and the AppImage): <prefix>/bin/codeman, and the tools in
    // <prefix>/lib/codeman/tools
    if (executableFolder.filename() == "bin")
        return executableFolder.parent_path() / "lib" / "codeman" / "tools";
#endif
    return executableFolder / "tools";
}

namespace {

/** [download]'s program in [folder], if it's there */
std::string programIn(const fs::path& folder, const PackDownload& download)
{
    std::error_code ec;
    // A program named with its extension (a .jar) is that file; a native one gets .exe on Windows
    const fs::path named(download.program);
    const fs::path program = folder / (named.has_extension() ? named : fs::path(download.program + programSuffix));
    return fs::is_regular_file(program, ec) ? program.string() : std::string();
}

} // namespace

void setServerInstallRoot(const fs::path& root) { installRoot() = root; }

const fs::path& serverInstallRoot() { return installRoot(); }

fs::path installFolder(const std::string& id, const std::optional<PackDownload>& download)
{
    if (!download || installRoot().empty())
        return {};
    return installRoot() / id / download->version;
}

std::string installedProgram(const std::string& id, const std::optional<PackDownload>& download)
{
    if (!download)
        return {};
    // The app's own copy first: it's the version the pack pins, and the full installer has it
    if (!bundledRoot().empty())
        if (std::string program = programIn(bundledRoot() / id / download->version, *download); !program.empty())
            return program;
    const fs::path folder = installFolder(id, download);
    return folder.empty() ? std::string() : programIn(folder, *download);
}

fs::path serverInstallFolder(const LanguageServerDef& def) { return installFolder(def.id, def.download); }

std::string installedServerProgram(const LanguageServerDef& def) { return installedProgram(def.id, def.download); }

std::string findServerProgram(const LanguageServerDef& def, const std::string& configured)
{
    std::error_code ec;
    auto runnable = [&](const fs::path& p) { return fs::is_regular_file(p, ec); };
    if (!configured.empty()) {
        if (runnable(configured))
            return configured;
        return findOnPath(configured);
    }
    std::vector<std::string> names = def.find;
    // A jar isn't on PATH: it's downloaded, or configured
    if (def.java > 0 && names.empty())
        return installedServerProgram(def);
    const std::string program = def.command.empty() ? std::string() : def.command[0];
    if (!program.empty() && fs::path(program).has_parent_path())
        return runnable(program) ? program : std::string();
    if (names.empty() && !program.empty())
        names.push_back(program);
    for (const std::string& name : names)
        if (std::string found = findOnPath(name); !found.empty())
            return found;
    // Then the usual install folders, with a "*" standing for a version
#ifdef _WIN32
    const std::string exe = ".exe";
#else
    const std::string exe;
#endif
    for (const std::string& pattern : def.searchPaths) {
        std::vector<fs::path> folders;
        const std::size_t star = pattern.find('*');
        if (star == std::string::npos) {
            folders.push_back(pattern);
        } else {
            const fs::path parent = fs::path(pattern.substr(0, star)).parent_path();
            const std::string head = fs::path(pattern.substr(0, star)).filename().string();
            const std::string rest = pattern.substr(star + 1); // "/bin"
            std::vector<fs::path> matches;
            for (const fs::directory_entry& entry : fs::directory_iterator(parent, ec))
                if (entry.path().filename().string().rfind(head, 0) == 0)
                    matches.push_back(fs::path(entry.path().string() + rest));
            // Newest first: llvm-21 before llvm-9
            std::sort(matches.begin(), matches.end(), [](const fs::path& a, const fs::path& b) {
                const std::string x = a.string(), y = b.string();
                return x.size() != y.size() ? x.size() > y.size() : x > y;
            });
            folders.insert(folders.end(), matches.begin(), matches.end());
        }
        for (const fs::path& folder : folders)
            for (const std::string& name : names)
                if (runnable(folder / (name + exe)))
                    return (folder / (name + exe)).string();
    }
    return installedServerProgram(def);
}

const LanguageDef* PackRegistry::forFile(const fs::path& path) const
{
    const std::string name = path.filename().string();
    // The last pack added wins, so a user's pack can take a file type over
    for (auto it = languages_.rbegin(); it != languages_.rend(); ++it)
        if (std::find((*it)->filenames.begin(), (*it)->filenames.end(), name) != (*it)->filenames.end())
            return it->get();
    const std::string ext = lower(path.extension().string());
    if (ext.empty())
        return nullptr;
    for (auto it = languages_.rbegin(); it != languages_.rend(); ++it)
        if (std::find((*it)->extensions.begin(), (*it)->extensions.end(), ext) != (*it)->extensions.end())
            return it->get();
    return nullptr;
}

const LanguageDef* PackRegistry::language(const std::string& id) const
{
    for (const auto& l : languages_)
        if (l->id == id)
            return l.get();
    return nullptr;
}

const LanguageDef* PackRegistry::byName(const std::string& name) const
{
    for (const auto& l : languages_)
        if (l->name == name)
            return l.get();
    return nullptr;
}

PackRegistry& packRegistry()
{
    static PackRegistry* registry = [] {
        auto* r = new PackRegistry();
        r->addBuiltin();
        return r;
    }();
    return *registry;
}

const LanguageSpec& cppLanguage()
{
    static const LanguageSpec spec = [] {
        const LanguageDef* cpp = packRegistry().language("cpp");
        return cpp ? cpp->spec : LanguageSpec{"cpp", builtinGrammar("cpp"), {}, {}, {}};
    }();
    return spec;
}

} // namespace cm
