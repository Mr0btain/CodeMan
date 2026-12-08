#pragma once

// Downloading a JDK: which distributions and versions there are, from the foojay Disco API (api.foojay.io), and
// installing one into CodeMan's own JDK folder (<data>/jdks). The API names the vendor's download and its SHA-256,
// or a checksum file beside it; a build with neither (Corretto's) or only a SHA-1 (Liberica's) isn't installed.
// Downloads are https only, with the system's curl; tar.gz archives (Linux, macOS) are unpacked with the system's
// tar, zips (Windows) with miniz. Nothing is left behind by a failure or a cancel, and a half-done JDK is never found.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cm {

/** The JDK a project gets when it needs one and there's none: OpenJDK as Eclipse Temurin, the LTS JDT LS needs */
inline constexpr const char* defaultJdkDistribution = "temurin";
inline constexpr int defaultJdkVersion = 21;

struct JdkDistribution {
    /** The API's name for it: "temurin" */
    std::string id;
    /** "Temurin" */
    std::string name;
    /** Built from GraalVM (native images), not only OpenJDK */
    bool graal = false;
};

struct JdkPackage {
    /** The API's id for this build */
    std::string id;
    std::string distribution;
    /** "21.0.13.1+2" */
    std::string javaVersion;
    int major = 0;
    /** A long-term support release */
    bool lts = false;
    /** "tar.gz" or "zip" */
    std::string archiveType;
    std::string filename;
    std::uint64_t size = 0;
};

/** Where a package downloads from, and what it must hash to */
struct JdkDownloadInfo {
    std::string url;
    /** Lowercase hex; empty when the API gives only [checksumUrl] */
    std::string sha256;
    /** A file holding the SHA-256 ("<hex>  <name>"), when the API doesn't give it */
    std::string checksumUrl;
};

/** The API's names for this machine */
struct JdkPlatform {
    /** "linux", "macos", "windows" */
    std::string os;
    /** "x64", "aarch64" */
    std::string arch;
    /** Linux's C library: "glibc" (musl builds are for Alpine); empty elsewhere */
    std::string libc;
    /** The archive types to ask for: tar.gz, or zip on Windows */
    std::vector<std::string> archives;

    static JdkPlatform current();
};

namespace disco {

/** https://api.foojay.io/disco/v3.0 */
const std::string& defaultBase();
std::string distributionsUrl(const std::string& base);
/** The newest build of each version of [distribution] for [platform]; of version [major] only, if it's set */
std::string packagesUrl(const std::string& base, const std::string& distribution, const JdkPlatform& platform, int major = 0);
std::string packageInfoUrl(const std::string& base, const std::string& id);

/** The maintained ones, Temurin first, then by name. Empty if [text] isn't the API's answer */
std::vector<JdkDistribution> parseDistributions(const std::string& text);
/**
 * The JDKs (not runtimes, not with JavaFX) in [text] for [platform], the newest build of each version, newest version
 * first. Only those the vendor's site serves directly
 */
std::vector<JdkPackage> parsePackages(const std::string& text, const JdkPlatform& platform);
/**
 * A package's download: an https URL (file:// too with [allowFile], for tests), and a SHA-256 or a file with one.
 * Null with [error] if it has neither
 */
std::optional<JdkDownloadInfo> parsePackageInfo(const std::string& text, std::string& error, bool allowFile = false);
/** The SHA-256 in a checksum file: its first 64 hex digits, lowercased; empty if none */
std::string parseChecksumFile(const std::string& text);

} // namespace disco

/** Gets [url]'s text with curl (https; file:// too with [allowFile], for tests). Null with [error] if it can't */
std::optional<std::string> fetchText(const std::string& url, std::string& error, const std::atomic<bool>& cancel,
                                     bool allowFile = false);

struct JdkInstallProgress {
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
    bool extracting = false;
};

struct JdkInstallResult {
    bool ok = false;
    /** The JDK's home (with bin/java), inside <root>/<distribution>-<version> */
    std::filesystem::path home;
    std::string error;
};

/** The folder [package] installs into, under [root] */
std::filesystem::path jdkInstallFolder(const std::filesystem::path& root, const JdkPackage& package);

/**
 * Downloads [package] from [info] into [root]. Blocks: run it on a thread. [progress] is called on that thread now
 * and then; [cancel] stops it. A JDK already installed there is returned as it is
 */
JdkInstallResult installJdk(const JdkPackage& package, const JdkDownloadInfo& info, const std::filesystem::path& root,
                            const std::function<void(const JdkInstallProgress&)>& progress,
                            const std::atomic<bool>& cancel, bool allowFile = false);

/**
 * The whole thing for [distribution]'s newest build of [major]: ask the API at [base], then install. What runs
 * when a project needs a JDK and has none
 */
JdkInstallResult downloadJdk(const std::string& base, const std::string& distribution, int major,
                             const std::filesystem::path& root,
                             const std::function<void(const JdkInstallProgress&)>& progress,
                             const std::atomic<bool>& cancel, bool allowFile = false);

} // namespace cm
