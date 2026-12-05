#pragma once

// Reading and writing source files as they are: the encoding, a byte order mark, "\n" or "\r\n" line ends. In memory
// the text is always UTF-8 and keeps the file's line ends, so saving writes back exactly what was read plus the
// edits, in the encoding it came in.
//
// Without a byte order mark, a file is UTF-8 if it's valid UTF-8, UTF-16 if every other byte is a NUL, and
// Windows-1252 otherwise (the usual encoding of old Windows sources; it maps every byte, so nothing is lost).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

enum class Encoding { Utf8, Utf16LE, Utf16BE, Windows1252, Latin1 };

/** "UTF-8", "UTF-16 LE", "Windows-1252", ... */
std::string encodingName(Encoding encoding);
std::optional<Encoding> encodingFromName(std::string_view name);
const std::vector<Encoding>& allEncodings();

/** [bytes] in [encoding] as UTF-8 */
std::string decodeText(std::string_view bytes, Encoding encoding);
/** UTF-8 [text] in [encoding]; nullopt if a character can't be written in it */
std::optional<std::string> encodeText(std::string_view text, Encoding encoding);
/** Whether [bytes] is valid UTF-8 */
bool isValidUtf8(std::string_view bytes);

struct TextFile {
    std::string text;      // UTF-8
    Encoding encoding = Encoding::Utf8;
    bool bom = false;      // the file started with a byte order mark (not kept in text)
    bool crlf = false;     // its first line end is "\r\n"
    bool binary = false;   // it has NUL bytes but isn't UTF-16: don't open it as text
    bool ok = false;       // it could be read
    std::uintmax_t size = 0;
    std::string error;
};

/** Reads [path]; files over [maxBytes] aren't read (ok false, error says why). [encoding] skips detection */
TextFile readTextFile(const std::filesystem::path& path, std::size_t maxBytes = 512u * 1024 * 1024,
                      std::optional<Encoding> encoding = std::nullopt);

/**
 * Writes UTF-8 [text] in [encoding] (with a byte order mark if [bom]) through a temporary file. False, with
 * [error] saying why, if it can't be written or has characters the encoding doesn't have
 */
bool writeTextFile(const std::filesystem::path& path, const std::string& text, bool bom,
                   Encoding encoding = Encoding::Utf8, std::string* error = nullptr);

} // namespace cm
