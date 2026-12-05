#pragma once

// Zip archives, through miniz: extracting the ones language servers are downloaded in, and writing small ones for
// tests

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace cm {

/**
 * Extracts every entry of [zip] into [dest], which is created. An entry naming a place outside [dest] (an absolute
 * path, a drive, "..") fails the whole archive before anything is written. Files the archive marks executable (Unix
 * modes) stay executable. [cancelled] is asked between entries. False with [error] if it didn't finish
 */
bool extractZip(const std::filesystem::path& zip, const std::filesystem::path& dest, std::string& error,
                const std::function<bool()>& cancelled = {});

/** An entry name that stays inside the folder it's extracted to: relative, no "..", no drive or backslash tricks */
bool safeZipName(const std::string& name);

struct ZipEntry {
    std::string name;
    std::string data;
};
/** Writes [entries] to a new zip at [path]; for tests */
bool writeZip(const std::filesystem::path& path, const std::vector<ZipEntry>& entries);

} // namespace cm
