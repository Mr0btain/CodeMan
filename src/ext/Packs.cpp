#include "Packs.hpp"

#include "core/Settings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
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

} // namespace

const TSLanguage* builtinGrammar(const std::string& name)
{
    if (name == "cpp")
        return tree_sitter_cpp();
    if (name == "cmake")
        return tree_sitter_cmake();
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
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    // Once per folder: the workbench can be made again in one run
    const fs::path key = fs::weakly_canonical(dir, ec);
    if (std::find(folders_.begin(), folders_.end(), key) != folders_.end())
        return;
    folders_.push_back(key);
    std::vector<fs::path> folders;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir, ec))
        if (entry.is_directory(ec) && fs::exists(entry.path() / "codeman-extension.json", ec))
            folders.push_back(entry.path());
    std::sort(folders.begin(), folders.end());
    for (const fs::path& folder : folders) {
        const auto manifest = readFile(folder / "codeman-extension.json");
        if (!manifest)
            continue;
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
        errors_.push_back(source + ": codeman-extension.json isn't valid JSON (" + problem + ")");
        return false;
    }
    if (!manifest.is_object() || !manifest.contains("id") || !manifest["id"].is_string()) {
        errors_.push_back(source + ": codeman-extension.json needs an \"id\"");
        return false;
    }
    PackInfo info;
    info.id = manifest["id"].get<std::string>();
    info.name = manifest.value("name", info.id);
    info.version = manifest.value("version", std::string());
    info.description = manifest.value("description", std::string());
    info.source = source;
    auto fail = [&](const std::string& what) { errors_.push_back(info.id + " (" + source + "): " + what); };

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

        // The grammar
        def.spec.id = def.id;
        const Json grammar = entry.value("grammar", Json());
        if (grammar.is_string()) {
            const std::string name = grammar.get<std::string>();
            if (name.rfind("builtin:", 0) == 0)
                def.spec.language = builtinGrammar(name.substr(8));
            if (!def.spec.language)
                fail("no built-in grammar \"" + name + "\"");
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
            for (const std::string& path : stringList(queries.is_object() ? queries.value(kind, Json()) : Json())) {
                const auto file = read(path);
                if (!file) {
                    fail(std::string("no ") + kind + " query " + path);
                    continue;
                }
                text += *file;
                text += '\n';
            }
            return text;
        };
        def.spec.highlightsQuery = query("highlights");
        def.spec.foldsQuery = query("folds");
        def.spec.outlineQuery = query("outline");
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
    packs_.push_back(std::move(info));
    return true;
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
