#include "core/Process.hpp"
#include "core/Sha256.hpp"
#include "lsp/LspClient.hpp"
#include "project/JdkDownload.hpp"
#include "project/Jdks.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

#include <cstdlib>

namespace fs = std::filesystem;

namespace {

std::string lower(std::string text)
{
    for (char& c : text)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

cm::JdkPlatform linuxArm()
{
    return {"linux", "aarch64", "glibc", {"tar.gz"}};
}

std::string package(const std::string& id, int major, const std::string& version, const std::string& extra = {})
{
    return R"({"id":")" + id + R"(","archive_type":"tar.gz","distribution":"temurin","major_version":)" +
           std::to_string(major) + R"(,"java_version":")" + version +
           R"(","term_of_support":")" + (major == 21 || major == 17 ? "lts" : "sts") +
           R"(","operating_system":"linux","lib_c_type":"glibc","architecture":"aarch64","package_type":"jdk",)"
           R"("javafx_bundled":false,"directly_downloadable":true,"filename":"jdk.tar.gz","size":1000)" + extra + "}";
}

#ifndef _WIN32
/** A .tar.gz of [dir]'s [top] folder */
bool tarGz(const fs::path& dir, const std::string& top, const fs::path& out)
{
    auto process = cm::Process::start({"tar", "-czf", out.string(), "-C", dir.string(), top});
    return process && process->wait() == 0;
}

/** A JDK's files under [dir]/[top] */
void fakeJdk(const TempDir& temp, const std::string& top)
{
    temp.write(top + "/release", "JAVA_VERSION=\"21.0.2\"\nIMPLEMENTOR=\"Eclipse Adoptium\"\n");
    temp.write(top + "/bin/java", "#!/bin/sh\n");
    temp.write(top + "/bin/javac", "#!/bin/sh\n");
    fs::permissions(temp.path / top / "bin/java", fs::perms::owner_all, fs::perm_options::add);
    // A link inside the JDK, as its legal/ folder has
    fs::create_directories(temp.path / top / "legal");
    fs::create_symlink("../release", temp.path / top / "legal/release");
}
#endif

} // namespace

TEST_CASE("the Disco API's answers")
{
    const cm::JdkPlatform platform = linuxArm();
    CHECK(cm::disco::packagesUrl("https://x/v3", "temurin", platform, 21) ==
          "https://x/v3/packages?distribution=temurin&version=21&operating_system=linux&architecture=aarch64"
          "&lib_c_type=glibc&archive_type=tar.gz&package_type=jdk&javafx_bundled=false&release_status=ga&latest=available");
    CHECK(cm::disco::packagesUrl("https://x/v3", "zulu", {"windows", "x64", "", {"zip"}}).find("&version=") == std::string::npos);

    // Distributions: the maintained OpenJDK and GraalVM builds, Temurin first
    const auto distributions = cm::disco::parseDistributions(R"({"result":[
        {"name":"Zulu","api_parameter":"zulu","maintained":true,"available":true,"build_of_openjdk":true},
        {"name":"Trava","api_parameter":"trava","maintained":false,"build_of_openjdk":true},
        {"name":"GraalVM Community","api_parameter":"graalvm_community","maintained":true,"build_of_graalvm":true},
        {"name":"Bad","api_parameter":"a&b","maintained":true,"build_of_openjdk":true},
        {"name":"Temurin","api_parameter":"temurin","maintained":true,"available":true,"build_of_openjdk":true}]})");
    REQUIRE(distributions.size() == 3);
    CHECK(distributions[0].id == "temurin");
    CHECK(distributions[1].name == "GraalVM Community");
    CHECK(distributions[1].graal);
    CHECK(distributions[2].id == "zulu");
    CHECK(cm::disco::parseDistributions("not json").empty());

    // Packages: JDKs for this platform, the newest build of each version
    const auto packages = cm::disco::parsePackages(
        R"({"result":[)" + package("a1", 21, "21.0.13+2") + "," + package("a2", 21, "21.0.12+1") + "," +
            package("b", 25, "25.0.1+8") + "," + package("musl", 17, "17.0.1", R"(,"lib_c_type":"musl")") + "," +
            package("fx", 17, "17.0.2", R"(,"javafx_bundled":true)") + "," +
            package("jre", 17, "17.0.3", R"(,"package_type":"jre")") + "," +
            package("site", 17, "17.0.4", R"(,"directly_downloadable":false)") + "," +
            package("x64", 17, "17.0.5", R"(,"architecture":"x64")") + "," +
            package("zip", 17, "17.0.6", R"(,"archive_type":"zip")") + "," + package("bad/id", 11, "11") + "]}",
        platform);
    REQUIRE(packages.size() == 2);
    CHECK(packages[0].major == 25);
    CHECK_FALSE(packages[0].lts);
    CHECK(packages[1].id == "a1");
    CHECK(packages[1].lts);
    CHECK(packages[1].javaVersion == "21.0.13+2");
    CHECK(packages[1].size == 1000);

    // Where it downloads from: https, with a SHA-256 or a file holding one
    std::string error;
    auto info = cm::disco::parsePackageInfo(
        R"({"result":[{"direct_download_uri":"https://e/jdk.tar.gz","checksum":"AB)" + std::string(62, 'c') +
            R"(","checksum_type":"sha256","checksum_uri":""}]})",
        error);
    REQUIRE(info);
    CHECK(info->sha256 == "ab" + std::string(62, 'c'));
    info = cm::disco::parsePackageInfo(
        R"({"result":[{"direct_download_uri":"https://e/jdk","checksum":"","checksum_type":"sha256","checksum_uri":"https://e/jdk.sha256"}]})",
        error);
    REQUIRE(info);
    CHECK(info->sha256.empty());
    CHECK(info->checksumUrl == "https://e/jdk.sha256");
    CHECK_FALSE(cm::disco::parsePackageInfo(
        R"({"result":[{"direct_download_uri":"https://e/jdk","checksum":"abc","checksum_type":"sha1","checksum_uri":""}]})", error));
    CHECK(error.find("only sha1") != std::string::npos);
    CHECK_FALSE(cm::disco::parsePackageInfo(
        R"({"result":[{"direct_download_uri":"http://e/jdk","checksum":")" + std::string(64, 'a') + R"(","checksum_type":"sha256"}]})",
        error));
    CHECK_FALSE(cm::disco::parsePackageInfo(R"({"result":[]})", error));

    const std::string hex = std::string(32, 'a') + std::string(32, 'B');
    CHECK(cm::disco::parseChecksumFile(hex + "  jdk.tar.gz\n") == lower(hex));
    CHECK(cm::disco::parseChecksumFile("sha: " + hex) == lower(hex));
    CHECK(cm::disco::parseChecksumFile(hex + "a").empty()); // 65 digits isn't one
    CHECK(cm::disco::parseChecksumFile("none").empty());
}

#ifndef _WIN32
TEST_CASE("a JDK is downloaded, checked and unpacked")
{
    if (cm::findOnPath("tar").empty() || cm::findOnPath("curl").empty()) {
        MESSAGE("tar or curl isn't installed");
        return;
    }
    TempDir temp;
    fakeJdk(temp, "jdk-21.0.2+13");
    const fs::path archive = temp.path / "jdk.tar.gz";
    REQUIRE(tarGz(temp.path, "jdk-21.0.2+13", archive));
    const std::string sum = *cm::sha256File(archive);
    const fs::path root = temp.path / "jdks";
    cm::JdkPackage package{"id", "temurin", "21.0.2+13", 21, true, "tar.gz", "jdk.tar.gz", fs::file_size(archive)};
    cm::JdkDownloadInfo info{cm::LspClient::fileUri(archive.string()), sum, ""};
    std::atomic<bool> cancel{false};

    SUBCASE("file:// only for tests")
    {
        const auto result = cm::installJdk(package, info, root, {}, cancel);
        CHECK_FALSE(result.ok);
        CHECK(result.error.find("https") != std::string::npos);
    }
    SUBCASE("installed, and found where CodeMan looks")
    {
        int calls = 0;
        const auto result = cm::installJdk(package, info, root, [&](const cm::JdkInstallProgress&) { ++calls; }, cancel, true);
        INFO(result.error);
        REQUIRE(result.ok);
        CHECK(result.home == root / "temurin-21.0.2+13");
        CHECK(calls > 0);
        const auto jdk = cm::readJdk(result.home);
        REQUIRE(jdk);
        CHECK(jdk->feature == 21);
        CHECK(jdk->compiler);
        // Nothing else is left in the folder
        int entries = 0;
        for ([[maybe_unused]] const auto& e : fs::directory_iterator(root))
            ++entries;
        CHECK(entries == 1);
        // Asked again, it's there already
        cm::JdkDownloadInfo gone{cm::LspClient::fileUri((temp.path / "nothing").string()), sum, ""};
        CHECK(cm::installJdk(package, gone, root, {}, cancel, true).ok);
    }
    SUBCASE("the checksum from a file beside it")
    {
        temp.write("jdk.sha256", sum + "  jdk.tar.gz\n");
        cm::JdkDownloadInfo viaFile{info.url, "", cm::LspClient::fileUri((temp.path / "jdk.sha256").string())};
        CHECK(cm::installJdk(package, viaFile, root, {}, cancel, true).ok);
    }
    SUBCASE("a checksum that doesn't match leaves nothing")
    {
        cm::JdkDownloadInfo wrong{info.url, std::string(64, '0'), ""};
        const auto result = cm::installJdk(package, wrong, root, {}, cancel, true);
        CHECK_FALSE(result.ok);
        CHECK(result.error.find("checksum") != std::string::npos);
        CHECK(fs::is_empty(root));
    }
    SUBCASE("a link out of the JDK's folder is refused")
    {
        fs::create_symlink("/etc", temp.path / "jdk-21.0.2+13/conf");
        REQUIRE(tarGz(temp.path, "jdk-21.0.2+13", archive));
        cm::JdkDownloadInfo linked{info.url, *cm::sha256File(archive), ""};
        const auto result = cm::installJdk(package, linked, root, {}, cancel, true);
        CHECK_FALSE(result.ok);
        CHECK(result.error.find("link out of its folder") != std::string::npos);
        CHECK(fs::is_empty(root));
    }
    SUBCASE("an archive with no JDK in it")
    {
        temp.write("empty/readme.txt", "hi");
        REQUIRE(tarGz(temp.path, "empty", archive));
        cm::JdkDownloadInfo empty{info.url, *cm::sha256File(archive), ""};
        const auto result = cm::installJdk(package, empty, root, {}, cancel, true);
        CHECK_FALSE(result.ok);
        CHECK(result.error.find("bin/java") != std::string::npos);
        CHECK(fs::is_empty(root));
    }
    SUBCASE("a macOS bundle's home is Contents/Home")
    {
        fakeJdk(temp, "jdk-mac/Contents/Home");
        REQUIRE(tarGz(temp.path, "jdk-mac", archive));
        cm::JdkDownloadInfo mac{info.url, *cm::sha256File(archive), ""};
        const auto result = cm::installJdk(package, mac, root, {}, cancel, true);
        INFO(result.error);
        REQUIRE(result.ok);
        CHECK(result.home == root / "temurin-21.0.2+13/Contents/Home");
    }
}
#endif

#ifndef _WIN32
TEST_CASE("downloadJdk asks the API, then installs what it names")
{
    if (cm::findOnPath("tar").empty() || cm::findOnPath("curl").empty())
        return;
    TempDir temp;
    fakeJdk(temp, "jdk-21.0.2+13");
    const fs::path archive = temp.path / "disco/jdk.tar.gz";
    fs::create_directories(archive.parent_path());
    REQUIRE(tarGz(temp.path, "jdk-21.0.2+13", archive));
    const cm::JdkPlatform platform = cm::JdkPlatform::current();
    std::string entry = package("p21", 21, "21.0.2+13");
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {R"("operating_system":"linux")", R"("operating_system":")" + platform.os + "\""},
             {R"("lib_c_type":"glibc")", R"("lib_c_type":")" + (platform.libc.empty() ? std::string("x") : platform.libc) + "\""},
             {R"("architecture":"aarch64")", R"("architecture":")" + platform.arch + "\""},
             {R"("archive_type":"tar.gz")", R"("archive_type":")" + platform.archives[0] + "\""}})
        entry.replace(entry.find(from), from.size(), to);
    temp.write("disco/packages", R"({"result":[)" + entry + "]}");
    temp.write("disco/jdk.sha256", *cm::sha256File(archive) + "  jdk.tar.gz\n");
    temp.write("disco/ids/p21", R"({"result":[{"direct_download_uri":")" + cm::LspClient::fileUri(archive.string()) +
                                    R"(","checksum":"","checksum_type":"","checksum_uri":")" +
                                    cm::LspClient::fileUri((temp.path / "disco/jdk.sha256").string()) + R"("}]})");
    const std::string base = cm::LspClient::fileUri((temp.path / "disco").string());
    std::atomic<bool> cancel{false};
    // Without file:// allowed, the stand-in's links are refused
    CHECK_FALSE(cm::downloadJdk(base, "temurin", 21, temp.path / "jdks", {}, cancel).ok);
    const auto result = cm::downloadJdk(base, "temurin", 21, temp.path / "jdks", {}, cancel, true);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(result.home == temp.path / "jdks/temurin-21.0.2+13");
    const auto none = cm::downloadJdk(base, "temurin", 99, temp.path / "jdks", {}, cancel, true);
    CHECK_FALSE(none.ok);
    CHECK(none.error == "there's no temurin 99 for this platform");
}
#endif

TEST_CASE("a real JDK from the Disco API (CODEMAN_TEST_JDK_DOWNLOAD: the folder to put it in)")
{
    const char* folder = std::getenv("CODEMAN_TEST_JDK_DOWNLOAD");
    if (!folder || !*folder)
        return;
    std::atomic<bool> cancel{false};
    // CODEMAN_TEST_JDK_DISTRIBUTION: another than Temurin
    const char* distribution = std::getenv("CODEMAN_TEST_JDK_DISTRIBUTION");
    const auto result = cm::downloadJdk(cm::disco::defaultBase(),
                                        distribution && *distribution ? distribution : cm::defaultJdkDistribution,
                                        cm::defaultJdkVersion, folder, {}, cancel);
    INFO(result.error);
    REQUIRE(result.ok);
    const auto jdk = cm::readJdk(result.home);
    REQUIRE(jdk);
    CHECK(jdk->feature == cm::defaultJdkVersion);
    CHECK(jdk->compiler);
    MESSAGE(std::string(jdk->name() + " in " + result.home.string()));
}
