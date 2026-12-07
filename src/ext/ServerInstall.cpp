#include "ServerInstall.hpp"

#include "core/Process.hpp"
#include "core/Sha256.hpp"
#include "core/Zip.hpp"

#include <chrono>
#include <filesystem>
#include <thread>

namespace cm {

namespace fs = std::filesystem;

InstallResult installServer(const LanguageServerDef& def, const std::function<void(const InstallProgress&)>& progress,
                            const std::atomic<bool>& cancel)
{
    return installDownload(def.name, def.id, def.download, progress, cancel);
}

InstallResult installDownload(const std::string& name, const std::string& id, const std::optional<PackDownload>& download,
                              const std::function<void(const InstallProgress&)>& progress, const std::atomic<bool>& cancel)
{
    InstallResult result;
    const fs::path folder = installFolder(id, download);
    if (folder.empty()) {
        result.error = name + " has no download for this platform";
        return result;
    }
    const PackDownload& d = *download;
    const fs::path dir = folder.parent_path();
    const fs::path part = dir / (d.version + ".zip.part");
    const fs::path staging = dir / (d.version + ".partial");
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        result.error = "couldn't create " + dir.string() + ": " + ec.message();
        return result;
    }
    auto cleanUp = [&] {
        fs::remove(part, ec);
        fs::remove_all(staging, ec);
    };
    cleanUp();

    // Download: https only, redirects too (file:// is for local copies and tests)
    const std::string curl = findOnPath("curl");
    if (curl.empty()) {
        result.error = "curl wasn't found, and CodeMan downloads with it";
        return result;
    }
    auto process = Process::start({curl, "--fail", "--silent", "--show-error", "--location", "--proto", "=https,file",
                                   "--proto-redir", "=https", "--retry", "2", "--connect-timeout", "30", "--output",
                                   part.string(), "--write-out", "%{http_code}", d.url});
    if (!process) {
        result.error = "curl didn't start";
        return result;
    }
    std::atomic<bool> finished{false};
    std::string written; // what --write-out prints: the HTTP status
    std::thread reader([&] {
        char buffer[256];
        while (const std::size_t n = process->read(buffer, sizeof buffer))
            written.append(buffer, n);
        finished = true;
    });
    while (!finished) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (cancel) {
            process->stop(0);
            break;
        }
        if (progress) {
            // Nothing written yet: file_size fails, and says so with -1
            const std::uintmax_t bytes = fs::file_size(part, ec);
            progress({ec ? 0 : std::uint64_t(bytes), d.size, false});
        }
    }
    reader.join();
    process->stop();
    if (cancel) {
        cleanUp();
        result.error = "cancelled";
        return result;
    }

    // Check it
    const std::optional<std::string> sum = sha256File(part);
    if (!sum || *sum != d.sha256) {
        const bool http = d.url.rfind("https://", 0) == 0 && !written.empty() && written != "200" && written != "000";
        result.error = !sum ? "the download failed" : "the download didn't match its checksum";
        if (http)
            result.error += " (HTTP " + written + ")";
        cleanUp();
        return result;
    }

    // Extract it beside the final folder, then move it in
    if (progress)
        progress({d.size, d.size, true});
    std::string error;
    if (!extractZip(part, staging, error, [&] { return cancel.load(); })) {
        cleanUp();
        result.error = error == "cancelled" ? error : "the archive couldn't be extracted: " + error;
        return result;
    }
    // A program named with its extension (a .jar) is that file; a native one gets .exe on Windows
#ifdef _WIN32
    const std::string programName = fs::path(d.program).has_extension() ? d.program : d.program + ".exe";
#else
    const std::string programName = d.program;
#endif
    const fs::path staged = staging / fs::path(programName);
    if (!fs::is_regular_file(staged, ec)) {
        cleanUp();
        result.error = "the archive has no " + programName;
        return result;
    }
#ifndef _WIN32
    fs::permissions(staged, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::add, ec);
#endif
    fs::remove_all(folder, ec);
    fs::rename(staging, folder, ec);
    if (ec) {
        result.error = "couldn't move it into " + folder.string() + ": " + ec.message();
        cleanUp();
        return result;
    }
    fs::remove(part, ec);
    result.ok = true;
    result.program = (folder / fs::path(programName)).string();
    return result;
}

} // namespace cm
