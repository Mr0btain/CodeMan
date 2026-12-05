#include "TextFile.hpp"

#include "Settings.hpp"

#include <algorithm>
#include <fstream>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

TextFile readTextFile(const fs::path& path, std::size_t maxBytes)
{
    TextFile file;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) {
        file.error = "Couldn't read " + path.filename().string();
        return file;
    }
    if (size > maxBytes) {
        file.error = path.filename().string() + " is too big to open (" + std::to_string(size / (1024 * 1024)) + " MB)";
        return file;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        file.error = "Couldn't open " + path.filename().string();
        return file;
    }
    file.text.resize(std::size_t(size));
    in.read(file.text.data(), std::streamsize(size));
    file.text.resize(std::size_t(in.gcount()));

    if (file.text.size() >= 3 && file.text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        file.bom = true;
        file.text.erase(0, 3);
    }
    const std::size_t probe = std::min<std::size_t>(file.text.size(), 8192);
    file.binary = std::find(file.text.begin(), file.text.begin() + std::ptrdiff_t(probe), '\0') !=
                  file.text.begin() + std::ptrdiff_t(probe);
    const std::size_t newline = file.text.find('\n');
    file.crlf = newline != std::string::npos && newline > 0 && file.text[newline - 1] == '\r';
    file.ok = true;
    return file;
}

bool writeTextFile(const fs::path& path, const std::string& text, bool bom)
{
    if (!bom)
        return writeFileAtomically(path, text);
    return writeFileAtomically(path, "\xEF\xBB\xBF" + text);
}

} // namespace cm
