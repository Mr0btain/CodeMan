#include "JavaProject.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>

namespace cm {

namespace fs = std::filesystem;

bool isJavaBuildProject(const fs::path& root)
{
    std::error_code ec;
    for (const char* file : {"pom.xml", "build.gradle", "build.gradle.kts", "settings.gradle", "settings.gradle.kts"})
        if (fs::is_regular_file(root / file, ec))
            return true;
    return false;
}

std::string javaPackageOf(std::string_view text)
{
    // Past comments and annotations to the first "package" keyword at the start of a statement
    std::size_t i = 0;
    auto skipSpace = [&] {
        for (;;) {
            while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
                ++i;
            if (text.compare(i, 2, "//") == 0) {
                const std::size_t end = text.find('\n', i);
                i = end == std::string_view::npos ? text.size() : end;
            } else if (text.compare(i, 2, "/*") == 0) {
                const std::size_t end = text.find("*/", i + 2);
                i = end == std::string_view::npos ? text.size() : end + 2;
            } else {
                return;
            }
        }
    };
    for (;;) {
        skipSpace();
        if (i < text.size() && text[i] == '@') {
            // A package annotation: @Name or @Name(...)
            ++i;
            while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' || text[i] == '.'))
                ++i;
            skipSpace();
            if (i < text.size() && text[i] == '(') {
                const std::size_t end = text.find(')', i);
                i = end == std::string_view::npos ? text.size() : end + 1;
            }
            continue;
        }
        break;
    }
    if (text.compare(i, 7, "package") != 0 || i + 7 >= text.size() || !std::isspace(static_cast<unsigned char>(text[i + 7])))
        return {};
    i += 7;
    std::string name;
    for (; i < text.size() && text[i] != ';'; ++i) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c)))
            continue;
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.' && c != '$')
            return {};
        name += c;
    }
    return i < text.size() ? name : std::string();
}

std::vector<std::string> javaSourceFolders(const fs::path& root, const std::vector<std::string>& files, std::size_t limit)
{
    std::set<std::string> folders;
    std::size_t read = 0;
    for (const std::string& file : files) {
        if (file.size() < 6 || file.compare(file.size() - 5, 5, ".java") != 0)
            continue;
        const std::size_t slash = file.rfind('/');
        const std::string folder = slash == std::string::npos ? std::string() : file.substr(0, slash);
        // A folder already known to be a source folder's package folder needs no read: most files share one
        bool known = false;
        for (const std::string& f : folders)
            if (folder == f || (folder.size() > f.size() && folder.compare(0, f.size(), f) == 0 && (f.empty() || folder[f.size()] == '/'))) {
                known = true;
                break;
            }
        if (known || read >= limit)
            continue;
        ++read;
        std::ifstream in(root / fs::path(file), std::ios::binary);
        std::string head(4096, '\0');
        in.read(head.data(), std::streamsize(head.size()));
        head.resize(std::size_t(in.gcount()));
        std::string package = javaPackageOf(head);
        std::replace(package.begin(), package.end(), '.', '/');
        std::string source = folder;
        if (!package.empty()) {
            if (folder == package)
                source.clear();
            else if (folder.size() > package.size() && folder.compare(folder.size() - package.size(), package.size(), package) == 0 &&
                     folder[folder.size() - package.size() - 1] == '/')
                source = folder.substr(0, folder.size() - package.size() - 1);
        }
        folders.insert(source.empty() ? "." : source);
    }
    // "." matched everything above; it stays only as itself
    return {folders.begin(), folders.end()};
}

} // namespace cm
