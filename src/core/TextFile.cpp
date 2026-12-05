#include "TextFile.hpp"

#include "Settings.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** Windows-1252's 0x80-0x9F; 0 where it has no character (those bytes map to the same C1 control codes) */
constexpr std::uint16_t cp1252High[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178,
};

void appendUtf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += char(c);
    } else if (c < 0x800) {
        out += char(0xC0 | (c >> 6));
        out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += char(0xE0 | (c >> 12));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xF0 | (c >> 18));
        out += char(0x80 | ((c >> 12) & 0x3F));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
}

/** The codepoint at [i] (advancing it); U+FFFD for a bad sequence */
char32_t nextCodepoint(std::string_view text, std::size_t& i)
{
    const auto c = static_cast<unsigned char>(text[i++]);
    if (c < 0x80)
        return c;
    const int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0)
        return 0xFFFD;
    char32_t value = c & (0x3F >> extra);
    for (int k = 0; k < extra; ++k) {
        if (i >= text.size() || (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            return 0xFFFD;
        value = (value << 6) | (static_cast<unsigned char>(text[i++]) & 0x3F);
    }
    return value;
}

/** Looks like UTF-16 without a byte order mark: NULs in most of the high (or low) bytes */
std::optional<Encoding> guessUtf16(std::string_view bytes)
{
    const std::size_t probe = std::min<std::size_t>(bytes.size(), 8192) & ~std::size_t(1);
    if (probe < 4)
        return std::nullopt;
    std::size_t evenZeros = 0, oddZeros = 0;
    for (std::size_t i = 0; i < probe; i += 2) {
        evenZeros += bytes[i] == '\0';
        oddZeros += bytes[i + 1] == '\0';
    }
    const std::size_t units = probe / 2;
    if (oddZeros * 10 >= units * 7 && evenZeros * 10 <= units)
        return Encoding::Utf16LE;
    if (evenZeros * 10 >= units * 7 && oddZeros * 10 <= units)
        return Encoding::Utf16BE;
    return std::nullopt;
}

} // namespace

std::string encodingName(Encoding encoding)
{
    switch (encoding) {
    case Encoding::Utf8: return "UTF-8";
    case Encoding::Utf16LE: return "UTF-16 LE";
    case Encoding::Utf16BE: return "UTF-16 BE";
    case Encoding::Windows1252: return "Windows-1252";
    case Encoding::Latin1: return "ISO-8859-1";
    }
    return "UTF-8";
}

std::optional<Encoding> encodingFromName(std::string_view name)
{
    for (Encoding e : allEncodings())
        if (encodingName(e) == name)
            return e;
    return std::nullopt;
}

const std::vector<Encoding>& allEncodings()
{
    static const std::vector<Encoding> all{Encoding::Utf8, Encoding::Utf16LE, Encoding::Utf16BE, Encoding::Windows1252,
                                           Encoding::Latin1};
    return all;
}

bool isValidUtf8(std::string_view bytes)
{
    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        int extra;
        char32_t min;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            min = 0x10000;
        } else {
            return false;
        }
        char32_t value = c & (0x3F >> extra);
        for (int k = 1; k <= extra; ++k) {
            if (i + std::size_t(k) >= bytes.size())
                return false;
            const auto d = static_cast<unsigned char>(bytes[i + std::size_t(k)]);
            if ((d & 0xC0) != 0x80)
                return false;
            value = (value << 6) | (d & 0x3F);
        }
        if (value < min || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            return false;
        i += std::size_t(extra) + 1;
    }
    return true;
}

std::string decodeText(std::string_view bytes, Encoding encoding)
{
    std::string out;
    switch (encoding) {
    case Encoding::Utf8:
        return std::string(bytes);
    case Encoding::Utf16LE:
    case Encoding::Utf16BE: {
        out.reserve(bytes.size());
        const bool little = encoding == Encoding::Utf16LE;
        auto unit = [&](std::size_t i) -> char16_t {
            const auto a = static_cast<unsigned char>(bytes[i]), b = static_cast<unsigned char>(bytes[i + 1]);
            return char16_t(little ? (a | (b << 8)) : ((a << 8) | b));
        };
        for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
            const char16_t u = unit(i);
            if (u >= 0xD800 && u <= 0xDBFF && i + 3 < bytes.size()) {
                const char16_t low = unit(i + 2);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    appendUtf8(out, 0x10000 + ((char32_t(u) - 0xD800) << 10) + (char32_t(low) - 0xDC00));
                    i += 2;
                    continue;
                }
            }
            appendUtf8(out, (u >= 0xD800 && u <= 0xDFFF) ? 0xFFFD : u);
        }
        return out;
    }
    case Encoding::Windows1252:
    case Encoding::Latin1:
        out.reserve(bytes.size() + bytes.size() / 8);
        for (char b : bytes) {
            const auto c = static_cast<unsigned char>(b);
            char32_t code = c;
            if (encoding == Encoding::Windows1252 && c >= 0x80 && c <= 0x9F && cp1252High[c - 0x80])
                code = cp1252High[c - 0x80];
            appendUtf8(out, code);
        }
        return out;
    }
    return std::string(bytes);
}

std::optional<std::string> encodeText(std::string_view text, Encoding encoding)
{
    std::string out;
    switch (encoding) {
    case Encoding::Utf8:
        return std::string(text);
    case Encoding::Utf16LE:
    case Encoding::Utf16BE: {
        out.reserve(text.size() * 2);
        const bool little = encoding == Encoding::Utf16LE;
        auto put = [&](char16_t u) {
            const char a = char(u & 0xFF), b = char(u >> 8);
            out += little ? a : b;
            out += little ? b : a;
        };
        for (std::size_t i = 0; i < text.size();) {
            const char32_t c = nextCodepoint(text, i);
            if (c >= 0x10000) {
                put(char16_t(0xD800 + ((c - 0x10000) >> 10)));
                put(char16_t(0xDC00 + ((c - 0x10000) & 0x3FF)));
            } else {
                put(char16_t(c));
            }
        }
        return out;
    }
    case Encoding::Windows1252:
    case Encoding::Latin1:
        out.reserve(text.size());
        for (std::size_t i = 0; i < text.size();) {
            const char32_t c = nextCodepoint(text, i);
            const bool unmapped1252 = c >= 0x80 && c <= 0x9F && cp1252High[c - 0x80] == 0;
            if (c < 0x80 || (c >= 0xA0 && c <= 0xFF) || (encoding == Encoding::Latin1 && c <= 0xFF) || unmapped1252) {
                out += char(c);
                continue;
            }
            bool found = false;
            if (encoding == Encoding::Windows1252)
                for (int k = 0; k < 32; ++k)
                    if (cp1252High[k] == c) {
                        out += char(0x80 + k);
                        found = true;
                        break;
                    }
            if (!found)
                return std::nullopt;
        }
        return out;
    }
    return std::string(text);
}

TextFile readTextFile(const fs::path& path, std::size_t maxBytes, std::optional<Encoding> forced)
{
    TextFile file;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) {
        file.error = "Couldn't read " + path.filename().string();
        return file;
    }
    file.size = size;
    if (size > maxBytes) {
        file.error = path.filename().string() + " is too big to open (" + std::to_string(size / (1024 * 1024)) + " MB)";
        return file;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        file.error = "Couldn't open " + path.filename().string();
        return file;
    }
    std::string bytes(std::size_t(size), '\0');
    in.read(bytes.data(), std::streamsize(size));
    bytes.resize(std::size_t(in.gcount()));

    // A byte order mark settles it
    std::string_view body = bytes;
    std::optional<Encoding> encoding = forced;
    auto startsWith = [&](std::string_view mark) { return body.substr(0, mark.size()) == mark; };
    if (startsWith("\xEF\xBB\xBF") && (!forced || forced == Encoding::Utf8)) {
        file.bom = true;
        body.remove_prefix(3);
        encoding = Encoding::Utf8;
    } else if (startsWith("\xFF\xFE") && (!forced || forced == Encoding::Utf16LE)) {
        file.bom = true;
        body.remove_prefix(2);
        encoding = Encoding::Utf16LE;
    } else if (startsWith("\xFE\xFF") && (!forced || forced == Encoding::Utf16BE)) {
        file.bom = true;
        body.remove_prefix(2);
        encoding = Encoding::Utf16BE;
    }
    if (!encoding)
        encoding = guessUtf16(body);
    if (!encoding) {
        const std::size_t probe = std::min<std::size_t>(body.size(), 8192);
        if (body.substr(0, probe).find('\0') != std::string_view::npos) {
            file.binary = true;
            file.ok = true;
            return file;
        }
        encoding = isValidUtf8(body) ? Encoding::Utf8 : Encoding::Windows1252;
    }
    file.encoding = *encoding;
    file.text = decodeText(body, *encoding);
    if (file.encoding == Encoding::Utf8 && file.text.size() == bytes.size())
        bytes.clear(); // the copy is the text; let go of the bytes early
    const std::size_t newline = file.text.find('\n');
    file.crlf = newline != std::string::npos && newline > 0 && file.text[newline - 1] == '\r';
    file.ok = true;
    return file;
}

bool writeTextFile(const fs::path& path, const std::string& text, bool bom, Encoding encoding, std::string* error)
{
    std::optional<std::string> bytes = encodeText(text, encoding);
    if (!bytes) {
        if (error)
            *error = "The text has characters " + encodingName(encoding) + " can't hold";
        return false;
    }
    if (bom) {
        const char* mark = encoding == Encoding::Utf16LE   ? "\xFF\xFE"
                           : encoding == Encoding::Utf16BE ? "\xFE\xFF"
                           : encoding == Encoding::Utf8    ? "\xEF\xBB\xBF"
                                                           : "";
        bytes->insert(0, mark);
    }
    if (!writeFileAtomically(path, *bytes)) {
        if (error)
            *error = "Couldn't write " + path.filename().string();
        return false;
    }
    return true;
}

} // namespace cm
