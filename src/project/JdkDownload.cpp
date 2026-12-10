#include "JdkDownload.hpp"

#include "core/Process.hpp"
#include "core/Sha256.hpp"
#include "core/Zip.hpp"
#include "project/Jdks.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <random>
#include <thread>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

bool isHex64(const std::string& text)
{
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isxdigit(c); });
}

std::string lower(std::string text)
{
    for (char& c : text)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

/** A folder name from [text]: letters, digits, '.', '-', '_' and '+'; anything else becomes '_' */
std::string folderName(const std::string& text)
{
    std::string out;
    for (char c : text)
        out += std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' || c == '+' ? c : '_';
    if (out.empty() || out[0] == '.')
        out.insert(out.begin(), '_');
    return out;
}

std::string randomSuffix()
{
    std::random_device device;
    std::uniform_int_distribution<int> digit(0, 15);
    std::string out;
    for (int i = 0; i < 12; ++i)
        out += "0123456789abcdef"[digit(device)];
    return out;
}

/** curl's arguments for [url]: https only (file:// too when allowed), redirects too, and failing on HTTP errors */
std::vector<std::string> curlArguments(const std::string& curl, bool allowFile)
{
    return {curl,      "--fail",  "--silent",          "--show-error", "--location", "--proto", allowFile ? "=https,file" : "=https",
            "--proto-redir", "=https", "--retry", "2", "--connect-timeout", "30"};
}

/** Runs curl to the end or until [cancel], keeping at most [keep] bytes of what it prints. Its exit code, or -1 */
int runCurl(std::vector<std::string> args, std::string& output, std::size_t keep, const std::atomic<bool>& cancel,
            const std::function<void()>& tick = {})
{
    ProcessOptions options;
    options.session = true;
    std::unique_ptr<Process> process = Process::start(args, options);
    if (!process)
        return -2;
    std::atomic<bool> finished{false};
    std::thread reader([&] {
        char buffer[8192];
        while (const std::size_t n = process->read(buffer, sizeof buffer))
            if (output.size() < keep)
                output.append(buffer, std::min(n, keep - output.size()));
        finished = true;
    });
    while (!finished) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (cancel) {
            process->stop(0);
            break;
        }
        if (tick)
            tick();
    }
    reader.join();
    return process->wait();
}

/** Every symbolic link under [dir] points inside it, and there's nothing but files, folders and links */
bool checkUnpacked(const fs::path& dir, std::string& error)
{
    std::error_code ec;
    const fs::path base = dir.lexically_normal();
    fs::recursive_directory_iterator it(dir, fs::directory_options::none, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::file_status status = it->symlink_status(ec);
        const std::string name = it->path().lexically_relative(dir).generic_string();
        if (fs::is_symlink(status)) {
            const fs::path target = fs::read_symlink(it->path(), ec);
            const fs::path resolved = (it->path().parent_path() / target).lexically_normal();
            const fs::path relative = resolved.lexically_relative(base);
            if (target.is_absolute() || target.has_root_name() || relative.empty() || *relative.begin() == "..") {
                error = "it holds a link out of its folder: " + name;
                return false;
            }
        } else if (!fs::is_regular_file(status) && !fs::is_directory(status)) {
            error = "it holds something that isn't a file or a folder: " + name;
            return false;
        }
    }
    if (ec) {
        error = "couldn't read what was unpacked: " + ec.message();
        return false;
    }
    return true;
}

/** The JDK's home in [folder]: itself, or its Contents/Home (a macOS bundle) */
std::optional<fs::path> homeIn(const fs::path& folder)
{
    if (readJdk(folder))
        return folder;
    if (readJdk(folder / "Contents" / "Home"))
        return folder / "Contents" / "Home";
    return std::nullopt;
}

} // namespace

JdkPlatform JdkPlatform::current()
{
    JdkPlatform p;
#ifdef _WIN32
    p.os = "windows";
    p.archives = {"zip"};
#elif defined(__APPLE__)
    p.os = "macos";
    p.archives = {"tar.gz"};
#else
    p.os = "linux";
    p.libc = "glibc";
    p.archives = {"tar.gz"};
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    p.arch = "aarch64";
#else
    p.arch = "x64";
#endif
    return p;
}

namespace disco {

const std::string& defaultBase()
{
    static const std::string base = "https://api.foojay.io/disco/v3.0";
    return base;
}

std::string distributionsUrl(const std::string& base)
{
    return base + "/distributions?include_versions=false&include_synonyms=false";
}

std::string packagesUrl(const std::string& base, const std::string& distribution, const JdkPlatform& platform, int major)
{
    std::string url = base + "/packages?distribution=" + distribution;
    if (major > 0)
        url += "&version=" + std::to_string(major);
    url += "&operating_system=" + platform.os + "&architecture=" + platform.arch;
    if (!platform.libc.empty())
        url += "&lib_c_type=" + platform.libc;
    for (const std::string& archive : platform.archives)
        url += "&archive_type=" + archive;
    return url + "&package_type=jdk&javafx_bundled=false&release_status=ga&latest=available";
}

std::string packageInfoUrl(const std::string& base, const std::string& id) { return base + "/ids/" + id; }

std::vector<JdkDistribution> parseDistributions(const std::string& text)
{
    const Json json = Json::parse(text, nullptr, false);
    std::vector<JdkDistribution> out;
    if (!json.is_object() || !json.contains("result") || !json["result"].is_array())
        return out;
    for (const Json& d : json["result"]) {
        if (!d.is_object() || !d.value("maintained", false) || !d.value("available", true))
            continue;
        const bool openjdk = d.value("build_of_openjdk", false);
        const bool graal = d.value("build_of_graalvm", false);
        const std::string id = d.value("api_parameter", std::string());
        const std::string name = d.value("name", std::string());
        if ((!openjdk && !graal) || id.empty() || name.empty())
            continue;
        if (!std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
            continue;
        out.push_back({id, name, graal});
    }
    std::sort(out.begin(), out.end(), [](const JdkDistribution& a, const JdkDistribution& b) {
        if ((a.id == defaultJdkDistribution) != (b.id == defaultJdkDistribution))
            return a.id == defaultJdkDistribution;
        return lower(a.name) < lower(b.name);
    });
    return out;
}

std::vector<JdkPackage> parsePackages(const std::string& text, const JdkPlatform& platform)
{
    const Json json = Json::parse(text, nullptr, false);
    std::map<int, JdkPackage, std::greater<int>> newest;
    if (!json.is_object() || !json.contains("result") || !json["result"].is_array())
        return {};
    for (const Json& p : json["result"]) {
        if (!p.is_object())
            continue;
        JdkPackage package;
        package.id = p.value("id", std::string());
        package.distribution = p.value("distribution", std::string());
        package.javaVersion = p.value("java_version", std::string());
        package.major = p.value("major_version", 0);
        package.lts = lower(p.value("term_of_support", std::string())) == "lts";
        package.archiveType = p.value("archive_type", std::string());
        package.filename = p.value("filename", std::string());
        package.size = p.contains("size") && p["size"].is_number_unsigned() ? p["size"].get<std::uint64_t>() : 0;
        const std::string os = p.value("operating_system", std::string());
        const bool osOk = os == platform.os;
        const bool libcOk = platform.libc.empty() || p.value("lib_c_type", std::string()) == platform.libc;
        const bool archiveOk = std::find(platform.archives.begin(), platform.archives.end(), package.archiveType) !=
                               platform.archives.end();
        if (package.id.empty() || package.major < 1 || !osOk || !libcOk || !archiveOk ||
            p.value("architecture", std::string()) != platform.arch || p.value("package_type", std::string()) != "jdk" ||
            p.value("javafx_bundled", false) || !p.value("directly_downloadable", false) ||
            !std::all_of(package.id.begin(), package.id.end(), [](unsigned char c) { return std::isalnum(c); }))
            continue;
        // The newest build of each version: the API lists the newest first, but don't count on it
        auto it = newest.find(package.major);
        if (it == newest.end() || it->second.javaVersion < package.javaVersion)
            newest[package.major] = std::move(package);
    }
    std::vector<JdkPackage> out;
    for (auto& [major, package] : newest)
        out.push_back(std::move(package));
    return out;
}

std::optional<JdkDownloadInfo> parsePackageInfo(const std::string& text, std::string& error, bool allowFile)
{
    auto secure = [allowFile](const std::string& url) {
        return url.rfind("https://", 0) == 0 || (allowFile && url.rfind("file://", 0) == 0);
    };
    const Json json = Json::parse(text, nullptr, false);
    if (!json.is_object() || !json.contains("result") || !json["result"].is_array() || json["result"].empty() ||
        !json["result"][0].is_object()) {
        error = "the JDK list didn't say where to download it from";
        return std::nullopt;
    }
    const Json& r = json["result"][0];
    JdkDownloadInfo info;
    info.url = r.value("direct_download_uri", std::string());
    if (!secure(info.url)) {
        error = "it isn't downloaded over https";
        return std::nullopt;
    }
    const std::string type = lower(r.value("checksum_type", std::string()));
    const std::string checksum = lower(r.value("checksum", std::string()));
    if (type == "sha256" && isHex64(checksum))
        info.sha256 = checksum;
    else if (const std::string uri = r.value("checksum_uri", std::string()); secure(uri))
        info.checksumUrl = uri;
    else {
        error = "its vendor doesn't publish a SHA-256 for it" + (type.empty() ? std::string() : " (only " + type + ")") +
                ", so CodeMan can't check the download";
        return std::nullopt;
    }
    return info;
}

std::string parseChecksumFile(const std::string& text)
{
    for (std::size_t i = 0; i + 64 <= text.size(); ++i) {
        if (i > 0 && std::isxdigit(static_cast<unsigned char>(text[i - 1])))
            continue;
        const std::string candidate = text.substr(i, 64);
        if (isHex64(candidate) && (i + 64 == text.size() || !std::isxdigit(static_cast<unsigned char>(text[i + 64]))))
            return lower(candidate);
    }
    return {};
}

} // namespace disco

std::optional<std::string> fetchText(const std::string& url, std::string& error, const std::atomic<bool>& cancel,
                                     bool allowFile)
{
    const std::string curl = findOnPath("curl");
    if (curl.empty()) {
        error = "curl wasn't found, and CodeMan downloads with it";
        return std::nullopt;
    }
    std::vector<std::string> args = curlArguments(curl, allowFile);
    // Quiet: its stderr is CodeMan's terminal, and the error below says what went wrong (a release feed that answers
    // 404 until there's a release would print there at every start)
    std::erase(args, std::string("--show-error"));
    for (const char* a : {"--max-time", "120", "--max-filesize", "16777216", "--"})
        args.push_back(a);
    args.push_back(url);
    std::string output;
    const int code = runCurl(args, output, 16 * 1024 * 1024, cancel);
    if (cancel) {
        error = "cancelled";
        return std::nullopt;
    }
    if (code != 0) {
        error = code == -2 ? "curl didn't start" : "couldn't reach " + url.substr(0, url.find('?')) + " (curl " + std::to_string(code) + ")";
        return std::nullopt;
    }
    return output;
}

fs::path jdkInstallFolder(const fs::path& root, const JdkPackage& package)
{
    return root / folderName(package.distribution + "-" + package.javaVersion);
}

JdkInstallResult installJdk(const JdkPackage& package, const JdkDownloadInfo& info, const fs::path& root,
                            const std::function<void(const JdkInstallProgress&)>& progress,
                            const std::atomic<bool>& cancel, bool allowFile)
{
    JdkInstallResult result;
    const fs::path target = jdkInstallFolder(root, package);
    if (auto home = homeIn(target)) {
        result.ok = true;
        result.home = *home;
        return result;
    }
    if (info.url.rfind("https://", 0) != 0 && !(allowFile && info.url.rfind("file://", 0) == 0)) {
        result.error = "it isn't downloaded over https";
        return result;
    }
    if (package.archiveType != "tar.gz" && package.archiveType != "zip") {
        result.error = "it comes as a " + package.archiveType + ", which CodeMan can't unpack";
        return result;
    }
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) {
        result.error = "couldn't make " + root.string() + ": " + ec.message();
        return result;
    }
    // Hidden while it's half done: findJdks skips nothing, but a folder starting with '.' has no bin/java at its top
    const std::string suffix = randomSuffix();
    const fs::path archive = root / (".download-" + suffix + "." + package.archiveType);
    const fs::path staging = root / (".partial-" + suffix);
    auto cleanUp = [&] {
        fs::remove(archive, ec);
        fs::remove_all(staging, ec);
    };
    auto fail = [&](std::string why) {
        cleanUp();
        result.error = cancel ? "cancelled" : std::move(why);
        return result;
    };

    // The checksum first: from the API, or the file it names
    std::string sha256 = info.sha256;
    if (sha256.empty()) {
        std::string error;
        const auto text = fetchText(info.checksumUrl, error, cancel, allowFile);
        if (!text)
            return fail("couldn't get its checksum: " + error);
        sha256 = disco::parseChecksumFile(*text);
        if (sha256.empty())
            return fail("its checksum file has no SHA-256 in it");
    }

    const std::string curl = findOnPath("curl");
    if (curl.empty())
        return fail("curl wasn't found, and CodeMan downloads with it");
    std::vector<std::string> args = curlArguments(curl, allowFile);
    for (const char* a : {"--max-filesize", "2147483648", "--output"})
        args.push_back(a);
    args.push_back(archive.string());
    args.push_back("--");
    args.push_back(info.url);
    std::string output;
    const int code = runCurl(args, output, 4096, cancel, [&] {
        if (progress) {
            const std::uintmax_t bytes = fs::file_size(archive, ec);
            progress({ec ? 0 : std::uint64_t(bytes), package.size, false});
        }
    });
    if (cancel)
        return fail("cancelled");
    if (code != 0)
        return fail(code == -2 ? "curl didn't start" : "the download failed (curl " + std::to_string(code) + ")");
    const std::optional<std::string> sum = sha256File(archive);
    if (!sum || *sum != sha256)
        return fail("the download didn't match its checksum");

    // Unpack beside the target, check it, then move it in
    if (progress)
        progress({package.size, package.size, true});
    if (package.archiveType == "zip") {
        std::string error;
        if (!extractZip(archive, staging, error, [&] { return cancel.load(); }, ZipLimits{4ull << 30, 100000}))
            return fail("couldn't unpack it: " + error);
    } else {
        const std::string tar = findOnPath("tar");
        if (tar.empty())
            return fail("tar wasn't found, and JDKs come as .tar.gz archives");
        fs::create_directories(staging, ec);
        // Not as the archive says for owners, and never outside the folder (tar refuses absolute names and "..")
        ProcessOptions options;
        options.mergeErrors = true;
        std::unique_ptr<Process> process = Process::start({tar, "-xzf", archive.string(), "-C", staging.string(),
#ifndef _WIN32
                                                           "--no-same-owner",
#endif
                                                           "--no-same-permissions"},
                                                          options);
        if (!process)
            return fail("tar didn't start");
        std::string said;
        char buffer[1024];
        while (const std::size_t n = process->read(buffer, sizeof buffer))
            if (said.size() < 4096)
                said.append(buffer, n);
        if (process->wait() != 0)
            return fail("couldn't unpack it" + (said.empty() ? std::string() : ": " + said.substr(0, said.find('\n'))));
    }
    if (cancel)
        return fail("cancelled");
    {
        std::string error;
        if (!checkUnpacked(staging, error))
            return fail(error);
    }
    // The archive holds one folder (jdk-21.0.2+13/), or the JDK itself
    fs::path top = staging;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec))
        entries.push_back(it->path());
    if (entries.size() == 1 && fs::is_directory(fs::symlink_status(entries[0], ec)))
        top = entries[0];
    const std::optional<fs::path> home = homeIn(top);
    if (!home)
        return fail("it has no bin/java");
    const fs::path inside = home->lexically_relative(top);
    fs::remove_all(target, ec);
    fs::rename(top, target, ec);
    if (ec)
        return fail("couldn't move it into " + target.string() + ": " + ec.message());
    cleanUp();
    result.ok = true;
    result.home = inside == "." ? target : target / inside;
    return result;
}

JdkInstallResult downloadJdk(const std::string& base, const std::string& distribution, int major, const fs::path& root,
                             const std::function<void(const JdkInstallProgress&)>& progress,
                             const std::atomic<bool>& cancel, bool allowFile)
{
    JdkInstallResult result;
    const JdkPlatform platform = JdkPlatform::current();
    std::string error;
    const auto list = fetchText(disco::packagesUrl(base, distribution, platform, major), error, cancel, allowFile);
    if (!list) {
        result.error = "couldn't get the list of JDKs: " + error;
        return result;
    }
    const std::vector<JdkPackage> packages = disco::parsePackages(*list, platform);
    const auto it = std::find_if(packages.begin(), packages.end(), [&](const JdkPackage& p) { return p.major == major; });
    if (it == packages.end()) {
        result.error = "there's no " + distribution + " " + std::to_string(major) + " for this platform";
        return result;
    }
    const auto infoText = fetchText(disco::packageInfoUrl(base, it->id), error, cancel, allowFile);
    if (!infoText) {
        result.error = "couldn't find where to download it: " + error;
        return result;
    }
    const std::optional<JdkDownloadInfo> info = disco::parsePackageInfo(*infoText, error, allowFile);
    if (!info) {
        result.error = error;
        return result;
    }
    return installJdk(*it, *info, root, progress, cancel, allowFile);
}

} // namespace cm
