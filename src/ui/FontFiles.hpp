#pragma once

// Fonts the user names in settings (editor.font.family), found among the system's font files and loaded into RmlUi,
// which draws only the fonts it was given

#include <filesystem>
#include <string>
#include <vector>

namespace cm {

/** The font folders of this system: the system's and the user's own */
std::vector<std::filesystem::path> fontFolders();

/**
 * The regular face of [family] in [folders]: a file named like the family ("Fira Code" finds FiraCode-Regular.ttf or
 * Fira Code.otf). Empty if there's none
 */
std::filesystem::path findFontFile(const std::string& family, const std::vector<std::filesystem::path>& folders);

/**
 * Loads [family] for RmlUi under that name, once; [family] may also be a .ttf or .otf file's path. Returns the name
 * to use in font-family, or an empty string (and [error]) if it can't be found or read
 */
std::string loadFontFamily(const std::string& family, std::string& error);

} // namespace cm
