#include "Jdks.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>

namespace cm {

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr const char* exe = ".exe";
#else
constexpr const char* exe = "";
#endif

/** A release file's value: KEY="value" */
std::string releaseValue(const std::string& text, const std::string& key)
{
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind(key + "=", 0) != 0)
            continue;
        std::string value = line.substr(key.size() + 1);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        return value;
    }
    return {};
}

std::string shortVendor(std::string vendor)
{
    // "Oracle Corporation" -> "Oracle"; "Eclipse Adoptium" stays
    for (const char* tail : {" Corporation", " Inc.", " Inc", " Ltd.", " B.V.", " s.r.o."})
        if (vendor.size() > std::char_traits<char>::length(tail) &&
            vendor.compare(vendor.size() - std::char_traits<char>::length(tail), std::string::npos, tail) == 0)
            vendor.erase(vendor.size() - std::char_traits<char>::length(tail));
    if (vendor == "N/A")
        vendor.clear();
    return vendor;
}

/** A JDK's folders: [dir] itself, or its Contents/Home (a macOS bundle) */
std::optional<Jdk> readAny(const fs::path& dir, const std::string& source)
{
    if (auto jdk = readJdk(dir, source))
        return jdk;
    return readJdk(dir / "Contents" / "Home", source);
}

} // namespace

std::string Jdk::name() const
{
    if (version.empty())
        return home.filename().string();
    return vendor.empty() ? "Java " + version : vendor + " " + version;
}

fs::path Jdk::java() const { return home / "bin" / (std::string("java") + exe); }

int javaFeature(const std::string& version)
{
    std::size_t i = 0;
    auto number = [&]() {
        int n = 0;
        bool any = false;
        while (i < version.size() && version[i] >= '0' && version[i] <= '9') {
            n = n * 10 + (version[i++] - '0');
            any = true;
        }
        return any ? n : -1;
    };
    int first = number();
    if (first == 1 && i < version.size() && version[i] == '.') {
        ++i;
        first = number(); // 1.8 -> 8
    }
    return first < 0 ? 0 : first;
}

std::optional<Jdk> readJdk(const fs::path& home, const std::string& source)
{
    std::error_code ec;
    if (home.empty() || !fs::is_regular_file(home / "bin" / (std::string("java") + exe), ec))
        return std::nullopt;
    Jdk jdk;
    jdk.home = home.lexically_normal();
    jdk.source = source;
    jdk.compiler = fs::is_regular_file(home / "bin" / (std::string("javac") + exe), ec);
    std::ifstream in(home / "release", std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    jdk.version = releaseValue(text, "JAVA_VERSION");
    jdk.feature = javaFeature(jdk.version);
    jdk.vendor = shortVendor(releaseValue(text, "IMPLEMENTOR"));
    return jdk;
}

JdkSearch JdkSearch::system()
{
    JdkSearch search;
    if (const char* home = std::getenv("JAVA_HOME"))
        search.javaHome = home;
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"))
        search.userHome = profile;
#else
    if (const char* home = std::getenv("HOME"))
        search.userHome = home;
#endif
    // The java on PATH, through its links: /usr/bin/java -> /usr/lib/jvm/x/bin/java
    if (const char* path = std::getenv("PATH")) {
#ifdef _WIN32
        const char separator = ';';
#else
        const char separator = ':';
#endif
        std::string all = path;
        std::size_t pos = 0;
        while (pos <= all.size()) {
            std::size_t end = all.find(separator, pos);
            if (end == std::string::npos)
                end = all.size();
            const fs::path candidate = fs::path(all.substr(pos, end - pos)) / (std::string("java") + exe);
            pos = end + 1;
            std::error_code ec;
            if (!candidate.parent_path().empty() && fs::is_regular_file(candidate, ec)) {
                search.pathJava = fs::canonical(candidate, ec);
                break;
            }
        }
    }
    auto add = [&](fs::path p, const char* source) { search.roots.emplace_back(std::move(p), source); };
#ifdef _WIN32
    for (const char* base : {"C:/Program Files", "C:/Program Files (x86)"})
        for (const char* vendor : {"Java", "Eclipse Adoptium", "Eclipse Foundation", "Microsoft", "Zulu", "Amazon Corretto",
                                   "BellSoft", "Semeru", "OpenJDK", "AdoptOpenJDK", "RedHat"})
            add(fs::path(base) / vendor, "System");
#elif defined(__APPLE__)
    add("/Library/Java/JavaVirtualMachines", "System");
    add(search.userHome / "Library/Java/JavaVirtualMachines", "System");
    add("/opt/homebrew/opt", "Homebrew"); // openjdk@21: has libexec/openjdk.jdk/Contents/Home
#else
    add("/usr/lib/jvm", "System");
    add("/usr/java", "System");
    add("/usr/local/java", "System");
    add("/opt/java", "System");
    add("/opt", "System");
#endif
    add(search.userHome / ".sdkman/candidates/java", "SDKMAN!");
    add(search.userHome / ".jdks", "IntelliJ");
    add(search.userHome / ".gradle/jdks", "Gradle");
    add(search.userHome / ".asdf/installs/java", "asdf");
    add(search.userHome / ".local/share/mise/installs/java", "mise");
    return search;
}

std::vector<Jdk> findJdks(const JdkSearch& search)
{
    std::vector<Jdk> found;
    std::set<fs::path> seen;
    auto consider = [&](std::optional<Jdk> jdk) {
        if (!jdk)
            return;
        std::error_code ec;
        fs::path real = fs::canonical(jdk->home, ec);
        if (ec)
            real = jdk->home;
        if (!seen.insert(real).second) {
            // Seen already: JAVA_HOME or PATH says more than "System"
            for (Jdk& j : found)
                if (fs::equivalent(j.home, real, ec) && (jdk->source == "JAVA_HOME" || jdk->source == "PATH") &&
                    j.source != "JAVA_HOME")
                    j.source = jdk->source;
            return;
        }
        jdk->home = real;
        found.push_back(std::move(*jdk));
    };
    if (!search.javaHome.empty())
        consider(readAny(fs::path(search.javaHome), "JAVA_HOME"));
    if (!search.pathJava.empty())
        consider(readJdk(search.pathJava.parent_path().parent_path(), "PATH"));
    for (const auto& [root, source] : search.roots) {
        std::error_code ec;
        std::vector<fs::path> dirs;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory(ec) && it->path().filename() != "current") // SDKMAN!'s link to one of the others
                dirs.push_back(it->path());
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path& dir : dirs) {
            consider(readAny(dir, source));
            consider(readJdk(dir / "libexec/openjdk.jdk/Contents/Home", source)); // Homebrew
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Jdk& a, const Jdk& b) {
        if (a.feature != b.feature)
            return a.feature > b.feature;
        if (a.compiler != b.compiler)
            return a.compiler;
        return a.version > b.version;
    });
    return found;
}

const Jdk* pickJdk(const std::vector<Jdk>& jdks, const fs::path& chosen, int minimum)
{
    std::error_code ec;
    if (!chosen.empty())
        for (const Jdk& j : jdks)
            if (j.home == chosen || fs::equivalent(j.home, chosen, ec))
                return &j;
    auto enough = [&](const Jdk& j) { return minimum == 0 || j.feature >= minimum; };
    for (const Jdk& j : jdks)
        if (j.source == "JAVA_HOME" && j.compiler && enough(j))
            return &j;
    for (const Jdk& j : jdks)
        if (j.compiler && enough(j))
            return &j;
    for (const Jdk& j : jdks)
        if (enough(j))
            return &j;
    return nullptr;
}

} // namespace cm
