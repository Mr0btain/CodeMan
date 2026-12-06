#include "Toolchains.hpp"

#include "core/Process.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <regex>
#include <set>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** What [argv] prints, stdout and stderr together */
std::string capture(const std::vector<std::string>& argv)
{
    std::unique_ptr<Process> process = Process::start(argv, ProcessOptions{.mergeErrors = true});
    if (!process)
        return {};
    process->closeInput();
    std::string out;
    char buffer[4096];
    while (const std::size_t n = process->read(buffer, sizeof buffer))
        out.append(buffer, n);
    process->wait();
    return out;
}

/** "13.2.0" before "9.4.0" */
bool newer(const std::string& a, const std::string& b)
{
    std::size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        auto part = [](const std::string& s, std::size_t& at) {
            long n = 0;
            while (at < s.size() && std::isdigit(static_cast<unsigned char>(s[at])))
                n = n * 10 + (s[at++] - '0');
            while (at < s.size() && !std::isdigit(static_cast<unsigned char>(s[at])))
                ++at;
            return n;
        };
        const long x = part(a, i), y = part(b, j);
        if (x != y)
            return x > y;
    }
    return false;
}

std::vector<fs::path> pathFolders()
{
    std::vector<fs::path> out;
    const char* path = std::getenv("PATH");
    if (!path)
        return out;
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    std::string_view rest(path);
    while (!rest.empty()) {
        const std::size_t end = rest.find(separator);
        if (end != 0)
            out.emplace_back(std::string(rest.substr(0, end)));
        if (end == std::string_view::npos)
            break;
        rest.remove_prefix(end + 1);
    }
    return out;
}

#ifdef _WIN32
std::vector<Toolchain> detectMsvc()
{
    std::vector<Toolchain> out;
    const char* programs = std::getenv("ProgramFiles(x86)");
    const fs::path vswhere = fs::path(programs ? programs : "C:\\Program Files (x86)") / "Microsoft Visual Studio" /
                             "Installer" / "vswhere.exe";
    std::error_code ec;
    if (!fs::exists(vswhere, ec))
        return out;
    const std::string listing =
        capture({vswhere.string(), "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-format", "value", "-property", "installationPath"});
    const std::string names = capture({vswhere.string(), "-products", "*", "-requires",
                                       "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-format", "value",
                                       "-property", "displayName"});
    const std::string versions = capture({vswhere.string(), "-products", "*", "-requires",
                                          "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-format", "value",
                                          "-property", "installationVersion"});
    auto lines = [](const std::string& text) {
        std::vector<std::string> out;
        std::size_t start = 0;
        while (start < text.size()) {
            std::size_t end = text.find('\n', start);
            if (end == std::string::npos)
                end = text.size();
            std::string line = text.substr(start, end - start);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            if (!line.empty())
                out.push_back(line);
            start = end + 1;
        }
        return out;
    };
    const std::vector<std::string> paths = lines(listing), displayNames = lines(names), installVersions = lines(versions);
    for (std::size_t i = 0; i < paths.size(); ++i) {
        Toolchain t;
        t.kind = Toolchain::Kind::MSVC;
        t.vcvars = fs::path(paths[i]) / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat";
        if (!fs::exists(t.vcvars, ec))
            continue;
        t.version = i < installVersions.size() ? installVersions[i] : std::string();
        const std::string shortVersion = t.version.substr(0, t.version.find('.', t.version.find('.') + 1));
        t.id = "msvc-" + shortVersion;
        t.name = (i < displayNames.size() ? displayNames[i] : std::string("Visual Studio")) +
                 (shortVersion.empty() ? "" : " (" + shortVersion + ")");
        t.cCompiler = t.cxxCompiler = "cl";
        out.push_back(std::move(t));
    }
    return out;
}
#endif

} // namespace

std::string parseCompilerVersion(std::string_view output, Toolchain::Kind* kind)
{
    const std::string text(output.substr(0, output.find('\n')));
    // "clang version 18.1.3 (...)", "Ubuntu clang version 18.1.3", "Apple clang version 15.0.0 (clang-1500...)"
    static const std::regex clang(R"(clang version (\d+(?:\.\d+)*))");
    // "g++ (Ubuntu 13.2.0-23ubuntu4) 13.2.0", "gcc (GCC) 14.1.1 20240522", "g++.exe (Rev2, Built by MSYS2) 13.2.0"
    static const std::regex gcc(R"(^\S*(?:gcc|g\+\+|c\+\+|cc)(?:-\d+)?(?:\.exe)? \(.*\) (\d+(?:\.\d+)+))");
    std::smatch m;
    if (std::regex_search(text, m, clang)) {
        if (kind)
            *kind = Toolchain::Kind::Clang;
        return m[1].str();
    }
    if (std::regex_search(text, m, gcc)) {
        if (kind)
            *kind = Toolchain::Kind::GCC;
        return m[1].str();
    }
    return {};
}

std::vector<Toolchain> detectToolchains()
{
    std::vector<Toolchain> found;
    std::set<fs::path> seen;
    // g++ and clang++, plain or versioned; the plain name first, so it names the toolchain
    static const std::regex cxxName(R"(^(g\+\+|clang\+\+)(-\d+(?:\.\d+)*)?(\.exe)?$)");
    for (const fs::path& dir : pathFolders()) {
        std::error_code ec;
        std::vector<fs::path> candidates;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (std::regex_match(it->path().filename().string(), cxxName))
                candidates.push_back(it->path());
        std::sort(candidates.begin(), candidates.end(),
                  [](const fs::path& a, const fs::path& b) { return a.filename().string().size() < b.filename().string().size(); });
        for (const fs::path& cxx : candidates) {
            const fs::path real = fs::weakly_canonical(cxx, ec);
            if (!fs::is_regular_file(real, ec) || !seen.insert(real).second)
                continue;
            Toolchain t;
            t.version = parseCompilerVersion(capture({cxx.string(), "--version"}), &t.kind);
            if (t.version.empty())
                continue;
            std::smatch m;
            const std::string name = cxx.filename().string();
            std::regex_match(name, m, cxxName);
            const std::string suffix = m[2].str();
            const std::string ext = m[3].str();
            t.cxxCompiler = cxx;
            t.cCompiler = cxx.parent_path() / ((t.kind == Toolchain::Kind::Clang ? "clang" : "gcc") + suffix + ext);
            if (!fs::exists(t.cCompiler, ec))
                t.cCompiler.clear();
            const std::string base = t.kind == Toolchain::Kind::Clang ? "clang" : "gcc";
            t.id = base + suffix;
            t.name = (t.kind == Toolchain::Kind::Clang ? "Clang " : "GCC ") + t.version;
            // The same id twice (g++ in two PATH folders): the second gets its folder
            if (std::any_of(found.begin(), found.end(), [&](const Toolchain& o) { return o.id == t.id; })) {
                t.id += "@" + dir.string();
                t.name += " (" + dir.string() + ")";
            }
            found.push_back(std::move(t));
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Toolchain& a, const Toolchain& b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        return newer(a.version, b.version);
    });
#ifdef _WIN32
    for (Toolchain& t : detectMsvc())
        found.push_back(std::move(t));
#endif
    return found;
}

const Toolchain* findToolchain(const std::vector<Toolchain>& all, const std::string& id)
{
    for (const Toolchain& t : all)
        if (t.id == id)
            return &t;
    return nullptr;
}

Environment parseSetOutput(std::string_view output)
{
    Environment out;
    std::size_t start = 0;
    while (start < output.size()) {
        std::size_t end = output.find('\n', start);
        if (end == std::string_view::npos)
            end = output.size();
        std::string_view line = output.substr(start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const std::size_t equals = line.find('=');
        if (equals != std::string_view::npos && equals > 0)
            out.emplace_back(std::string(line.substr(0, equals)), std::string(line.substr(equals + 1)));
        start = end + 1;
    }
    return out;
}

Environment toolchainEnvironment(const Toolchain& toolchain)
{
#ifdef _WIN32
    if (toolchain.kind != Toolchain::Kind::MSVC || toolchain.vcvars.empty())
        return {};
    // cmd's own quoting: the whole command in one more pair of quotes
    const std::string script = "\"\"" + toolchain.vcvars.string() + "\" x64 >nul && set\"";
    const std::string output = capture({"cmd.exe", "/d", "/s", "/c", script});
    Environment env = parseSetOutput(output);
    // Without INCLUDE it didn't work
    const bool ok = std::any_of(env.begin(), env.end(), [](const auto& v) { return v.first == "INCLUDE"; });
    return ok ? env : Environment{};
#else
    (void)toolchain;
    return {};
#endif
}

std::vector<std::string> toolchainCacheArguments(const Toolchain& toolchain)
{
    std::vector<std::string> out;
    if (toolchain.kind == Toolchain::Kind::MSVC)
        return out;
    if (!toolchain.cCompiler.empty())
        out.push_back("-DCMAKE_C_COMPILER=" + toolchain.cCompiler.string());
    out.push_back("-DCMAKE_CXX_COMPILER=" + toolchain.cxxCompiler.string());
    return out;
}

} // namespace cm
