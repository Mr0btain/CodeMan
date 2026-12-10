#include "ui/FontFiles.hpp"

#include <RmlUi/Core/Core.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>

namespace fs = std::filesystem;

namespace cm {

namespace {

/** Lower case, letters and digits only: "Fira Code" and "FiraCode-Regular" compare by "firacode..." */
std::string squash(const std::string& text)
{
    std::string out;
    for (char c : text)
        if (std::isalnum(static_cast<unsigned char>(c)))
            out += char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool fontFile(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext == ".ttf" || ext == ".otf";
}

fs::path home()
{
    const char* value = std::getenv("HOME");
    return value ? fs::path(value) : fs::path();
}

} // namespace

std::vector<fs::path> fontFolders()
{
    std::vector<fs::path> folders;
#if defined(_WIN32)
    if (const char* windows = std::getenv("WINDIR"))
        folders.push_back(fs::path(windows) / "Fonts");
    if (const char* local = std::getenv("LOCALAPPDATA"))
        folders.push_back(fs::path(local) / "Microsoft/Windows/Fonts");
#elif defined(__APPLE__)
    folders = {"/System/Library/Fonts", "/Library/Fonts"};
    if (!home().empty())
        folders.push_back(home() / "Library/Fonts");
#else
    folders = {"/usr/share/fonts", "/usr/local/share/fonts"};
    if (const char* data = std::getenv("XDG_DATA_HOME"))
        folders.push_back(fs::path(data) / "fonts");
    if (!home().empty()) {
        folders.push_back(home() / ".local/share/fonts");
        folders.push_back(home() / ".fonts");
    }
#endif
    return folders;
}

fs::path findFontFile(const std::string& family, const std::vector<fs::path>& folders)
{
    const std::string want = squash(family);
    if (want.empty())
        return {};
    // Best first: the family's name alone, then with "regular", then a name the family starts with (Windows names
    // files short, like consola.ttf for Consolas)
    fs::path exact, regular, shortened;
    for (const fs::path& folder : folders) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
             it != end && !ec; it.increment(ec)) {
            if (it.depth() > 4) {
                it.disable_recursion_pending();
                continue;
            }
            const fs::path& path = it->path();
            if (!fontFile(path))
                continue;
            const std::string name = squash(path.stem().string());
            if (name == want && exact.empty())
                exact = path;
            else if ((name == want + "regular" || name == want + "book") && regular.empty())
                regular = path;
            else if (want.size() > name.size() && want.size() - name.size() <= 1 && want.rfind(name, 0) == 0 &&
                     shortened.empty())
                shortened = path;
        }
    }
    return !regular.empty() ? regular : !exact.empty() ? exact : shortened;
}

std::string loadFontFamily(const std::string& family, std::string& error)
{
    // Loaded once each: RmlUi keeps faces until it shuts down
    static std::map<std::string, std::string> loaded;
    if (auto it = loaded.find(family); it != loaded.end())
        return it->second;
    fs::path file;
    std::string name = family;
    if (fontFile(family)) {
        // A file only by its full path: a relative one would depend on the current folder
        if (!fs::path(family).is_absolute() || !fs::is_regular_file(family)) {
            error = "The font file " + family + " isn't there; give its full path";
            return {};
        }
        file = family;
        name = fs::path(family).stem().string();
    } else {
        file = findFontFile(family, fontFolders());
    }
    if (file.empty()) {
        error = "No font named \"" + family + "\" was found; the editor uses its own";
        return {};
    }
    if (!Rml::LoadFontFace(file.string(), name, Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Auto)) {
        error = "Couldn't read the font " + file.string();
        return {};
    }
    loaded[family] = name;
    return name;
}

} // namespace cm
