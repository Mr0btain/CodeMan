#pragma once

// Reading and writing source files as they are: UTF-8, with or without a byte order mark, "\n" or "\r\n" line ends.
// The text in memory keeps the file's line ends, so saving writes back exactly what was read plus the edits.

#include <filesystem>
#include <string>

namespace cm {

struct TextFile {
    std::string text;
    bool bom = false;      // the file started with a UTF-8 byte order mark (not kept in text)
    bool crlf = false;     // its first line end is "\r\n"
    bool binary = false;   // it has a NUL byte near the start: don't open it as text
    bool ok = false;       // it could be read
    std::string error;
};

/** Reads [path]; files over [maxBytes] aren't read (ok false, error says why) */
TextFile readTextFile(const std::filesystem::path& path, std::size_t maxBytes = 512u * 1024 * 1024);

/** Writes [text] (and a byte order mark if [bom]) through a temporary file */
bool writeTextFile(const std::filesystem::path& path, const std::string& text, bool bom);

} // namespace cm
