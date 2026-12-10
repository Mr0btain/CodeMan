#include "Settings.hpp"

#include <cctype>
#include <fstream>
#include <random>
#include <sstream>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

namespace {

const char* const defaults = R"({
    // Colors: "bench", "copper" or "mono", dark or light
    "theme": { "palette": "bench", "dark": true },
    "workbench": {
        // Panels sit edge to edge, without the gaps and rounded corners
        "compact": false,
        // The main menu: "menuBar", "button" (one ☰ button) or "auto" (the button, but a menu bar on macOS)
        "mainMenu": "auto",
        // The whole window's size, from 0.8 to 1.6 (1: the display's own scale). Takes effect at the next start
        "scale": 1.0
    },
    "editor": {
        // Spaces a tab stands for, and what the Tab key inserts
        "tabSize": 4,
        "insertSpaces": true,
        // Parameter names and deduced types from the language server, shown in the code (not while soft-wrapping)
        "inlayHints": true,
        // Colors from the language server where it knows more than the syntax: parameters, fields, macros, ...
        "semanticHighlighting": true,
        // Marks every use of the symbol at the caret (or of the selected text). "color" is "grey", "accent", "yellow",
        // "green", "red" (the theme's) or your own "#rrggbb"; "opacity" is how strong, from 0 to 1
        "occurrences": { "enabled": true, "color": "grey", "opacity": 0.16 },
        // "family" is a monospace font installed on this system, by name ("Fira Code") or a .ttf or .otf file's full
        // path; empty is CodeMan's own (JetBrains Mono). "size" is in the window's units (0: 14); "lineHeight" is a multiple of
        // the size (0: CodeMan's). Only your own settings can set "family"
        "font": { "family": "", "size": 0, "lineHeight": 0 },
        "lineNumbers": true,
        // Dots for spaces, lines for tabs
        "showWhitespace": false,
        "indentGuides": true,
        "highlightCurrentLine": true,
        "caretBlink": true,
        // Typing ( [ { " or ' adds the closing one
        "autoCloseBrackets": true
    },
    "files": {
        // Folders and files left out of the project tree and Go to File. A name, or a pattern with * in it
        "exclude": [".git", ".svn", ".hg", ".cache", ".idea", ".vs", ".vscode", "node_modules", "build",
                    "cmake-build-*", "out", "__pycache__", ".DS_Store", "*.o", "*.obj"],
        // On save: spaces and tabs at the ends of lines go (not on the caret's line, and not in Markdown)
        "trimTrailingWhitespace": false,
        // On save: the file ends with a line break
        "insertFinalNewline": false
    },
    // Language servers, by id. "path" picks the program (empty: look for it), "args" are added to the pack's
    "lsp": {
        "clangd": { "enabled": true, "path": "", "args": [] }
    },
    // CMake projects. "path" picks the program (empty: cmake on PATH); "autoReload" configures again when a CMake
    // file changes; "toolchain" picks the compilers (empty: CMake's choice; Build > Toolchains lists them). Only
    // your own settings can set "path" and "toolchain"
    "cmake": { "path": "", "autoReload": true, "toolchain": "" },
    // Makefile projects (a Makefile and no CMakeLists.txt). "path" picks the program (empty: make on PATH). Only your
    // own settings can set it
    "make": { "path": "" },
    // The debugger. "adapter" is "gdb", "lldb-dap", "codelldb", or empty for whichever is installed (lldb-dap first with a Clang
    // toolchain or on macOS); "path" picks the program (gdb needs 14 or newer). Only your own settings can set them.
    // "inlineValues" shows the paused frame's values at the ends of its lines
    "debugger": { "adapter": "", "path": "", "inlineValues": true },
    // The Terminal window. "shell" is the program and its arguments (empty: $SHELL, or PowerShell on Windows); only
    // your own settings can set it. "scrollback" is how many lines it keeps
    "terminal": { "shell": [], "scrollback": 10000 },
    // Git. "path" picks the program (empty: git on PATH); only your own settings can set it
    "git": { "path": "" },
    // Language servers, debuggers, JDKs and build tools CodeMan can get for you. "download": "automatic" gets one
    // the first time a project needs it, "ask" asks first, "never" doesn't offer. Only your own settings can set it
    "tools": { "download": "automatic" },
    // Once a day, ask CodeMan's releases whether there's a newer version, and say so once. Nothing is downloaded or
    // installed; Help > Check for Updates asks at any time. Only your own settings can set it
    "updates": { "check": true },
    // Open the last project when CodeMan starts without one named
    "startup": { "reopenLastProject": true },
    // Shortcuts that differ from the IntelliJ-style defaults: { "command.id": "Ctrl+Shift+X" }, "" to remove one.
    // Only your own settings can set them
    "keybindings": {}
}
)";

/** Removes line and block comments and trailing commas, leaving strings alone */
std::string stripJsonc(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    bool inString = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (inString) {
            out += c;
            if (c == '\\' && i + 1 < text.size())
                out += text[++i];
            else if (c == '"')
                inString = false;
            continue;
        }
        if (c == '"') {
            inString = true;
            out += c;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n')
                ++i;
            out += '\n';
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) {
                if (text[i] == '\n')
                    out += '\n'; // keep line numbers right for errors
                ++i;
            }
            ++i;
        } else if (c == ',') {
            // A trailing comma: the next thing that isn't space is } or ]
            std::size_t j = i + 1;
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j])))
                ++j;
            if (j < text.size() && (text[j] == '}' || text[j] == ']'))
                continue;
            out += c;
        } else {
            out += c;
        }
    }
    return out;
}

/** Looks [key] up as nested objects ("editor.tabSize"), then as one flat key */
const nlohmann::json* find(const nlohmann::json& root, std::string_view key)
{
    if (!root.is_object())
        return nullptr;
    const auto flat = root.find(std::string(key));
    if (flat != root.end())
        return &*flat;
    const nlohmann::json* at = &root;
    std::size_t start = 0;
    while (start <= key.size()) {
        const std::size_t dot = key.find('.', start);
        const std::string part(key.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start));
        if (!at->is_object())
            return nullptr;
        const auto it = at->find(part);
        if (it == at->end())
            return nullptr;
        at = &*it;
        if (dot == std::string_view::npos)
            return at;
        start = dot + 1;
    }
    return nullptr;
}

} // namespace

nlohmann::json parseJsonc(std::string_view text, std::string* error)
{
    try {
        return nlohmann::json::parse(stripJsonc(text));
    } catch (const nlohmann::json::parse_error& e) {
        if (error)
            *error = e.what();
        return nullptr;
    }
}

bool writeFileAtomically(const fs::path& file, std::string_view text)
{
    std::error_code ec;
    if (file.has_parent_path())
        fs::create_directories(file.parent_path(), ec);
    std::random_device random;
    const fs::path temporary = file.parent_path() / (file.filename().string() + ".tmp" + std::to_string(random() % 100000));
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(text.data(), std::streamsize(text.size()));
        out.flush();
        if (!out) {
            out.close();
            fs::remove(temporary, ec);
            return false;
        }
    }
    fs::rename(temporary, file, ec);
    if (ec) {
        fs::remove(temporary, ec);
        return false;
    }
    return true;
}

Settings::Settings()
{
    layers_[int(Layer::Defaults)] = parseJsonc(defaults);
    layers_[int(Layer::User)] = Json::object();
    layers_[int(Layer::Project)] = Json::object();
}

const char* Settings::defaultsText() { return defaults; }

Settings::Json Settings::read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return Json::object(); // no file yet: nothing set
    std::stringstream text;
    text << in.rdbuf();
    std::string problem;
    Json json = parseJsonc(text.str(), &problem);
    if (json.is_null() || !json.is_object()) {
        error_ = file.filename().string() + ": " + (problem.empty() ? "not a JSON object" : problem);
        return Json::object();
    }
    return json;
}

void Settings::loadUser(const fs::path& file)
{
    userFile_ = file;
    error_.clear();
    layers_[int(Layer::User)] = read(file);
    changed();
}

void Settings::loadProject(const fs::path& file)
{
    projectFile_ = file;
    layers_[int(Layer::Project)] = file.empty() ? Json::object() : read(file);
    changed();
}

void Settings::reload()
{
    error_.clear();
    if (!userFile_.empty())
        layers_[int(Layer::User)] = read(userFile_);
    if (!projectFile_.empty())
        layers_[int(Layer::Project)] = read(projectFile_);
    changed();
}

Settings::Json Settings::value(std::string_view key) const
{
    for (int layer = 2; layer >= 0; --layer)
        if (const Json* found = find(layers_[layer], key))
            return *found;
    return nullptr;
}

Settings::Json Settings::userValue(std::string_view key) const
{
    for (Layer layer : {Layer::User, Layer::Defaults})
        if (const Json* found = find(layers_[int(layer)], key))
            return *found;
    return nullptr;
}

bool Settings::set(std::string_view key, Json value)
{
    Json& user = layers_[int(Layer::User)];
    // Replace a flat key if the file has one, else set it nested
    if (user.contains(std::string(key))) {
        user[std::string(key)] = std::move(value);
    } else {
        Json* at = &user;
        std::size_t start = 0;
        for (;;) {
            const std::size_t dot = key.find('.', start);
            const std::string part(key.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start));
            if (dot == std::string_view::npos) {
                (*at)[part] = std::move(value);
                break;
            }
            Json& next = (*at)[part];
            if (!next.is_object())
                next = Json::object();
            at = &next;
            start = dot + 1;
        }
    }
    changed();
    // Comments in the user's file are lost when CodeMan writes it; Phase 2's settings UI edits the text instead
    return userFile_.empty() || writeFileAtomically(userFile_, user.dump(4) + "\n");
}

void Settings::changed()
{
    for (const auto& handler : handlers_)
        handler();
}

} // namespace cm
