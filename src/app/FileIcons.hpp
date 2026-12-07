#pragma once

// File-type icons for the project tree and the editor tabs: an outline file with a mark for the type, tinted by a
// class (cm-ft-source, cm-ft-header, ...) whose color comes from the theme. CodeMan ships these under
// src/app/ui/icons until the kit has a code-tools set.

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace cm {

struct FileIcon {
    std::string src;
    std::string tint; // a cm-ft-* class
};

inline FileIcon fileIcon(const std::filesystem::path& path, bool directory = false)
{
    if (directory)
        return {"tm://icons/folder.svg", "cm-ft-folder"};
    std::string name = path.filename().string();
    std::string ext = path.extension().string();
    auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    };
    name = lower(name);
    ext = lower(ext);
    if (name == "cmakelists.txt" || ext == ".cmake" || name == "cmakepresets.json" || name == "cmakeuserpresets.json")
        return {"codeman://icons/file-cmake.svg", "cm-ft-cmake"};
    if (name == ".gitignore" || name == ".gitattributes" || name == ".gitmodules" || name == ".gitkeep")
        return {"codeman://icons/file-git.svg", "cm-ft-git"};
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c++" || ext == ".mm" || ext == ".ixx" || ext == ".cppm")
        return {"codeman://icons/file-cpp.svg", "cm-ft-source"};
    if (ext == ".c" || ext == ".m")
        return {"codeman://icons/file-c.svg", "cm-ft-source"};
    if (ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" || ext == ".h++" || ext == ".inl" || ext == ".ipp")
        return {"codeman://icons/file-h.svg", "cm-ft-header"};
    if (ext == ".kt" || ext == ".kts")
        return {"codeman://icons/file-kotlin.svg", "cm-ft-kotlin"};
    if (ext == ".java")
        return {"codeman://icons/file-java.svg", "cm-ft-java"};
    if (ext == ".md" || ext == ".markdown")
        return {"codeman://icons/file-md.svg", "cm-ft-markdown"};
    if (ext == ".json" || ext == ".jsonc")
        return {"codeman://icons/file-json.svg", "cm-ft-json"};
    return {"tm://icons/file-text.svg", "cm-ft-plain"};
}

} // namespace cm
