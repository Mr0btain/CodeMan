#include "ext/Installer.hpp"

#include "core/Process.hpp"
#include "core/Settings.hpp"
#include "core/Zip.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <random>
#include <thread>

namespace fs = std::filesystem;

namespace cm {

using Json = nlohmann::json;

namespace {

const char* const manifestName = "codeman-extension.json";
const char* const originName = ".codeman-origin.json";
const char* const permissionNames[] = {"files", "process", "network", "commands"};

/** A name for a hidden folder beside the packs: [prefix] and 16 random hex digits */
fs::path hiddenFolder(const fs::path& dir, const std::string& prefix)
{
    std::random_device random;
    for (;;) {
        char name[17];
        std::snprintf(name, sizeof name, "%08x%08x", random(), random());
        const fs::path path = dir / (prefix + name);
        std::error_code ec;
        if (!fs::exists(path, ec))
            return path;
    }
}

std::optional<std::string> readText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), {});
}

/** The last non-empty line of [text], at most 300 bytes: what a failed program said */
std::string lastLine(const std::string& text)
{
    std::size_t end = text.find_last_not_of(" \t\r\n");
    if (end == std::string::npos)
        return {};
    const std::size_t start = text.find_last_of('\n', end);
    std::string line = text.substr(start == std::string::npos ? 0 : start + 1, end + 1 - (start == std::string::npos ? 0 : start + 1));
    if (line.size() > 300)
        line = line.substr(0, 300) + "…";
    return line;
}

/** Fails on a symbolic link anywhere in [dir], or more than [limits]; skips nothing */
bool checkTree(const fs::path& dir, const InstallLimits& limits, std::string& error, InstallJob* job)
{
    std::error_code ec;
    std::uintmax_t bytes = 0;
    std::size_t files = 0;
    fs::recursive_directory_iterator it(dir, fs::directory_options::none, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (job && job->cancelled()) {
            error = "cancelled";
            return false;
        }
        const fs::file_status status = it->symlink_status(ec);
        if (fs::is_symlink(status)) {
            error = "it holds a symbolic link: " + it->path().lexically_relative(dir).generic_string();
            return false;
        }
        if (fs::is_regular_file(status)) {
            bytes += it->file_size(ec);
            if (++files > limits.files) {
                error = "it holds more than " + std::to_string(limits.files) + " files";
                return false;
            }
            if (bytes > limits.bytes) {
                error = "it's more than " + std::to_string(limits.bytes / (1024 * 1024)) + " MB";
                return false;
            }
        } else if (!fs::is_directory(status)) {
            error = "it holds something that isn't a file or a folder: " +
                    it->path().lexically_relative(dir).generic_string();
            return false;
        }
    }
    if (ec) {
        error = "couldn't read it: " + ec.message();
        return false;
    }
    return true;
}

/** Copies [from] into [to], file by file: no links, nothing past [limits], and not its .git */
bool copyTree(const fs::path& from, const fs::path& to, const InstallLimits& limits, std::string& error, InstallJob* job)
{
    std::error_code ec;
    std::uintmax_t bytes = 0;
    std::size_t files = 0;
    fs::create_directories(to, ec);
    fs::recursive_directory_iterator it(from, fs::directory_options::none, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (job && job->cancelled()) {
            error = "cancelled";
            return false;
        }
        const fs::path relative = it->path().lexically_relative(from);
        const fs::file_status status = it->symlink_status(ec);
        if (fs::is_symlink(status)) {
            error = "it holds a symbolic link: " + relative.generic_string();
            return false;
        }
        if (fs::is_directory(status)) {
            if (it->path().filename() == ".git") {
                it.disable_recursion_pending();
                continue;
            }
            fs::create_directories(to / relative, ec);
        } else if (fs::is_regular_file(status)) {
            bytes += it->file_size(ec);
            if (++files > limits.files || bytes > limits.bytes) {
                error = files > limits.files ? "it holds more than " + std::to_string(limits.files) + " files"
                                             : "it's more than " + std::to_string(limits.bytes / (1024 * 1024)) + " MB";
                return false;
            }
            fs::copy_file(it->path(), to / relative, fs::copy_options::overwrite_existing, ec);
        } else {
            error = "it holds something that isn't a file or a folder: " + relative.generic_string();
            return false;
        }
        if (ec) {
            error = "couldn't copy " + relative.generic_string() + ": " + ec.message();
            return false;
        }
    }
    if (ec) {
        error = "couldn't read it: " + ec.message();
        return false;
    }
    return true;
}

/** git clone, with no prompts, no links, no submodules, and no protocols but https and ssh; its .git removed */
bool cloneRepo(const std::string& url, const fs::path& to, const InstallLimits& limits, std::string& error,
               InstallJob* job)
{
    const std::string git = findOnPath("git");
    if (git.empty()) {
        error = "git isn't installed, or isn't on the PATH";
        return false;
    }
    ProcessOptions options;
    options.mergeErrors = true;
    options.session = true;
    options.tree = true;
    options.environment = {{"GIT_TERMINAL_PROMPT", "0"},
                           {"GCM_INTERACTIVE", "never"},
                           {"GIT_SSH_COMMAND", "ssh -o BatchMode=yes"},
                           // Not the user's templates (hooks in them would run on checkout)
                           {"GIT_TEMPLATE_DIR", ""}};
    std::unique_ptr<Process> process =
        Process::start({git, "-c", "protocol.allow=never", "-c", "protocol.https.allow=always", "-c",
                        "protocol.ssh.allow=always", "-c", "core.symlinks=false", "-c", "core.hooksPath=",
                        "clone", "--depth", "1", "--no-recurse-submodules", "--quiet", "--", url, to.string()},
                       options);
    if (!process) {
        error = "couldn't start git";
        return false;
    }
    if (job)
        job->running(process.get());
    // A watchdog for the time limit
    std::mutex mutex;
    std::condition_variable done;
    bool finished = false;
    bool timedOut = false;
    bool tooBig = false;
    // A watchdog for the time limit and the size: git is stopped as soon as the clone passes the limits, not after.
    // The pack in .git and the files checked out from it are both on disk, so twice the bytes; .git's files don't count
    std::thread watchdog([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(limits.seconds);
        std::unique_lock lock(mutex);
        while (!done.wait_for(lock, std::chrono::milliseconds(250), [&] { return finished; })) {
            if (std::chrono::steady_clock::now() >= deadline) {
                timedOut = true;
                process->terminate();
                return;
            }
            std::uintmax_t bytes = 0;
            std::size_t files = 0;
            std::error_code ec;
            fs::recursive_directory_iterator it(to, fs::directory_options::none, ec);
            for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                const fs::file_status status = it->symlink_status(ec);
                if (!fs::is_regular_file(status))
                    continue;
                bytes += it->file_size(ec);
                const fs::path relative = it->path().lexically_relative(to);
                if (relative.empty() || *relative.begin() != ".git")
                    ++files;
            }
            if (bytes > 2 * limits.bytes || files > limits.files) {
                tooBig = true;
                process->terminate();
                return;
            }
        }
    });
    std::string output;
    char buffer[4096];
    while (const std::size_t n = process->read(buffer, sizeof buffer))
        if (output.size() < 64 * 1024)
            output.append(buffer, n);
    const int code = process->wait();
    {
        std::lock_guard lock(mutex);
        finished = true;
    }
    done.notify_all();
    watchdog.join();
    if (job)
        job->running(nullptr);
    if (job && job->cancelled()) {
        error = "cancelled";
        return false;
    }
    if (timedOut) {
        error = "git took more than " + std::to_string(limits.seconds) + " seconds";
        return false;
    }
    if (tooBig) {
        error = "it's more than " + std::to_string(limits.bytes / (1024 * 1024)) + " MB, or more than " +
                std::to_string(limits.files) + " files";
        return false;
    }
    if (code != 0) {
        const std::string said = lastLine(output);
        error = "git clone failed" + (said.empty() ? std::string() : ": " + said);
        return false;
    }
    std::error_code ec;
    fs::remove_all(to / ".git", ec);
    return true;
}

bool safeRelative(const std::string& path)
{
    const fs::path p(path);
    return !path.empty() && p.is_relative() && !p.has_root_name() && path.find('\\') == std::string::npos &&
           std::none_of(p.begin(), p.end(), [](const fs::path& part) { return part == ".."; });
}

/** The id in [folder]'s manifest, or empty */
std::string idIn(const fs::path& folder)
{
    const auto text = readText(folder / manifestName);
    if (!text)
        return {};
    const Json manifest = parseJsonc(*text);
    return manifest.is_object() && manifest.contains("id") && manifest["id"].is_string() ? manifest["id"].get<std::string>()
                                                                                         : std::string();
}

/** [manifest]'s facts into [staged]; false with [error] if it can't be installed */
bool readManifest(const Json& manifest, StagedPack& staged, std::string& error)
{
    if (!manifest.is_object() || !manifest.contains("id") || !manifest["id"].is_string()) {
        error = "codeman-extension.json needs an \"id\"";
        return false;
    }
    staged.id = manifest["id"].get<std::string>();
    if (!installableId(staged.id)) {
        error = "its id, \"" + staged.id.substr(0, 80) +
                "\", isn't one: lowercase letters, digits, '.', '-' and '_', at most 64";
        return false;
    }
    auto text = [&](const char* key, std::string& out) {
        if (manifest.contains(key) && manifest[key].is_string())
            out = manifest[key].get<std::string>().substr(0, 400);
    };
    staged.name = staged.id;
    text("name", staged.name);
    text("version", staged.version);
    text("description", staged.description);
    if (manifest.contains("main")) {
        const Json& main = manifest["main"];
        if (!main.is_string() || !safeRelative(main.get<std::string>()) ||
            fs::path(main.get<std::string>()).extension() != ".wasm") {
            error = "\"main\" must be a .wasm file in the pack's folder";
            return false;
        }
        std::error_code ec;
        if (!fs::is_regular_file(staged.dir / fs::path(main.get<std::string>()), ec)) {
            error = "its \"main\", " + main.get<std::string>() + ", isn't there";
            return false;
        }
        staged.code = true;
    }
    if (manifest.contains("permissions")) {
        const Json& permissions = manifest["permissions"];
        if (!permissions.is_array()) {
            error = "\"permissions\" must be a list";
            return false;
        }
        for (const Json& p : permissions) {
            const std::string name = p.is_string() ? p.get<std::string>() : std::string();
            if (std::find(std::begin(permissionNames), std::end(permissionNames), name) == std::end(permissionNames)) {
                error = "it asks for a permission there isn't: " + (p.is_string() ? name.substr(0, 80) : p.dump().substr(0, 80));
                return false;
            }
            if (std::find(staged.permissions.begin(), staged.permissions.end(), name) == staged.permissions.end())
                staged.permissions.push_back(name);
        }
    }
    auto entries = [&](const char* key) {
        const Json list = manifest.value(key, Json::array());
        return list.is_array() ? list : Json::array();
    };
    for (const Json& language : entries("languages")) {
        staged.needsRestart = true;
        if (!language.is_object())
            continue;
        const Json grammar = language.value("grammar", Json());
        if (grammar.is_object() && grammar.contains("library"))
            staged.native.push_back("a grammar library (" + grammar.value("library", std::string()).substr(0, 100) + ")");
    }
    for (const auto& [key, what] : {std::pair{"languageServers", "the language server "},
                                    std::pair{"debugAdapters", "the debug adapter "},
                                    std::pair{"buildTools", "the build tool "}})
        for (const Json& entry : entries(key)) {
            staged.needsRestart = true;
            if (!entry.is_object())
                continue;
            std::string name = entry.value("name", entry.value("id", std::string())).substr(0, 100);
            staged.native.push_back(what + name);
        }
    return true;
}

} // namespace

void InstallJob::cancel()
{
    cancelled_ = true;
    std::lock_guard lock(mutex_);
    if (process_)
        process_->terminate();
}

void InstallJob::running(Process* process)
{
    std::lock_guard lock(mutex_);
    process_ = process;
    if (process_ && cancelled_)
        process_->terminate();
}

bool installableId(const std::string& id)
{
    if (id.empty() || id.size() > 64 || !(std::islower(static_cast<unsigned char>(id[0])) || std::isdigit(static_cast<unsigned char>(id[0]))))
        return false;
    if (id.back() == '.')
        return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
}

std::optional<InstallOrigin> originOf(const std::string& source, std::string& error)
{
    const std::size_t from = source.find_first_not_of(" \t\r\n");
    if (from == std::string::npos) {
        error = "say where to install from";
        return std::nullopt;
    }
    const std::string text = source.substr(from, source.find_last_not_of(" \t\r\n") - from + 1);
    if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) {
        error = "it has control characters in it";
        return std::nullopt;
    }
    // Git: https:// and ssh:// URLs, and scp-like user@host:path. Not file://, http:// or git's other transports
    auto hostOk = [](const std::string& rest) { return !rest.empty() && rest[0] != '-' && rest[0] != '/'; };
    if (text.rfind("https://", 0) == 0 || text.rfind("ssh://", 0) == 0) {
        const std::string rest = text.substr(text.find("://") + 3);
        if (!hostOk(rest) || text.find(' ') != std::string::npos) {
            error = "that isn't a URL git can clone";
            return std::nullopt;
        }
        // No passwords or tokens: the origin is written to disk and shown. An ssh user name is fine
        const std::string authority = rest.substr(0, rest.find_first_of("/?#"));
        if (const std::size_t at = authority.rfind('@'); at != std::string::npos) {
            const bool https = text.rfind("https://", 0) == 0;
            if (https || authority.substr(0, at).find(':') != std::string::npos) {
                error = "leave the password or token out of the URL: git asks your credential helper for it";
                return std::nullopt;
            }
        }
        return InstallOrigin{"git", text};
    }
    if (text.rfind("http://", 0) == 0 || text.find("://") != std::string::npos) {
        error = "only https:// and ssh:// git URLs (and user@host:path): not unencrypted or local ones";
        return std::nullopt;
    }
    if (const std::size_t at = text.find('@'), colon = text.find(':');
        at != std::string::npos && colon != std::string::npos && at < colon && text.find('/') > colon &&
        text.find(' ') == std::string::npos && at > 0 && text[0] != '-' && hostOk(text.substr(at + 1))) {
        return InstallOrigin{"git", text};
    }
    const fs::path path = fs::path(text);
    std::error_code ec;
    if (!path.is_absolute()) {
        error = "give the whole path, or a git URL";
        return std::nullopt;
    }
    if (fs::is_directory(path, ec))
        return InstallOrigin{"folder", fs::weakly_canonical(path, ec).string()};
    if (fs::is_regular_file(path, ec)) {
        if (path.extension() == ".cmx" || path.extension() == ".zip")
            return InstallOrigin{"archive", fs::weakly_canonical(path, ec).string()};
        error = "that file isn't a .cmx archive";
        return std::nullopt;
    }
    error = "there's nothing at " + text;
    return std::nullopt;
}

std::optional<StagedPack> stage(const InstallOrigin& origin, const fs::path& extensionsDir, std::string& error,
                                InstallJob* job, const InstallLimits& limits)
{
    std::error_code ec;
    fs::create_directories(extensionsDir, ec);
    if (ec) {
        error = "couldn't make " + extensionsDir.string() + ": " + ec.message();
        return std::nullopt;
    }
    StagedPack staged;
    staged.origin = origin;
    staged.staging = hiddenFolder(extensionsDir, ".staging-");
    // Whatever goes wrong from here, nothing is left behind
    struct Cleanup {
        fs::path dir;
        bool keep = false;
        ~Cleanup()
        {
            std::error_code ec;
            if (!keep)
                fs::remove_all(dir, ec);
        }
    } cleanup{staged.staging};
    const fs::path into = staged.staging / "pack";
    bool ok = false;
    if (origin.kind == "folder") {
        // Not a pack already in the extensions folder, or the folder holding them
        const fs::path from = fs::weakly_canonical(origin.location, ec);
        const fs::path packs = fs::weakly_canonical(extensionsDir, ec);
        const auto [a, b] = std::mismatch(packs.begin(), packs.end(), from.begin(), from.end());
        if (a == packs.end() || std::mismatch(from.begin(), from.end(), packs.begin(), packs.end()).first == from.end()) {
            error = "it's in the extensions folder already";
            return std::nullopt;
        }
        ok = copyTree(from, into, limits, error, job);
    } else if (origin.kind == "archive") {
        ok = extractZip(origin.location, into, error, [job] { return job && job->cancelled(); },
                        ZipLimits{limits.bytes, limits.files});
    } else if (origin.kind == "git") {
        ok = cloneRepo(origin.location, into, limits, error, job);
    } else {
        error = "it isn't a folder, an archive or a git URL";
    }
    if (!ok)
        return std::nullopt;
    if (!checkTree(into, limits, error, job))
        return std::nullopt;
    // The pack is at the top, or in the one folder there
    staged.dir = into;
    if (!fs::is_regular_file(into / manifestName, ec)) {
        std::vector<fs::path> entries;
        for (const fs::directory_entry& entry : fs::directory_iterator(into, ec))
            entries.push_back(entry.path());
        if (entries.size() == 1 && fs::is_directory(entries[0], ec) && fs::is_regular_file(entries[0] / manifestName, ec))
            staged.dir = entries[0];
        else {
            error = "there's no codeman-extension.json in it";
            return std::nullopt;
        }
    }
    const auto text = readText(staged.dir / manifestName);
    std::string problem;
    const Json manifest = text ? parseJsonc(*text, &problem) : Json();
    if (!text || !problem.empty()) {
        error = "codeman-extension.json isn't valid JSON" + (problem.empty() ? std::string() : " (" + problem + ")");
        return std::nullopt;
    }
    if (!readManifest(manifest, staged, error))
        return std::nullopt;
    cleanup.keep = true;
    return staged;
}

std::optional<fs::path> installedFolder(const fs::path& extensionsDir, const std::string& id)
{
    std::error_code ec;
    // Its own name first, then any other: one put there by hand can be named anything
    if (installableId(id) && fs::is_directory(extensionsDir / id, ec) && idIn(extensionsDir / id) == id)
        return extensionsDir / id;
    for (const fs::directory_entry& entry : fs::directory_iterator(extensionsDir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.' || !entry.is_directory(ec) || entry.is_symlink(ec))
            continue;
        if (idIn(entry.path()) == id)
            return entry.path();
    }
    return std::nullopt;
}

std::optional<fs::path> commit(const StagedPack& staged, const fs::path& extensionsDir, std::string& error)
{
    std::error_code ec;
    const std::optional<fs::path> existing = installedFolder(extensionsDir, staged.id);
    const fs::path target = existing ? *existing : extensionsDir / staged.id;
    if (!existing && fs::exists(fs::symlink_status(target, ec))) {
        error = "there's something named " + staged.id + " in the extensions folder already";
        return std::nullopt;
    }
    fs::path old;
    if (existing) {
        old = hiddenFolder(extensionsDir, ".old-");
        fs::rename(target, old, ec);
        if (ec) {
            error = "couldn't move the one installed aside (" + ec.message() +
                    "): a file in it may be in use; restart CodeMan and try again";
            return std::nullopt;
        }
    }
    fs::rename(staged.dir, target, ec);
    if (ec) {
        error = "couldn't move it into place: " + ec.message();
        std::error_code back;
        if (existing)
            fs::rename(old, target, back);
        return std::nullopt;
    }
    Json origin = {{"kind", staged.origin.kind}, {"location", staged.origin.location}};
    writeFileAtomically(target / originName, origin.dump(2) + "\n");
    fs::remove_all(staged.staging, ec);
    if (existing)
        fs::remove_all(old, ec); // what can't go yet, cleanUp() does at the next start
    return target;
}

void discard(const StagedPack& staged)
{
    std::error_code ec;
    if (!staged.staging.empty())
        fs::remove_all(staged.staging, ec);
}

bool uninstall(const fs::path& extensionsDir, const std::string& id, std::string& error)
{
    const std::optional<fs::path> folder = installedFolder(extensionsDir, id);
    if (!folder) {
        error = id + " isn't installed in " + extensionsDir.string();
        return false;
    }
    return uninstallFolder(extensionsDir, *folder, error);
}

bool uninstallFolder(const fs::path& extensionsDir, const fs::path& folder, std::string& error)
{
    std::error_code ec;
    const std::string name = folder.filename().string();
    if (folder.parent_path() != extensionsDir || name.empty() || name[0] == '.' ||
        !fs::is_directory(fs::symlink_status(folder, ec))) {
        error = folder.string() + " isn't a pack in " + extensionsDir.string();
        return false;
    }
    const fs::path aside = hiddenFolder(extensionsDir, ".removed-");
    fs::rename(folder, aside, ec);
    if (ec) {
        error = "couldn't move it (" + ec.message() + "): a file in it may be in use; restart CodeMan and try again";
        return false;
    }
    fs::remove_all(aside, ec);
    return true;
}

void cleanUp(const fs::path& extensionsDir)
{
    std::error_code ec;
    std::vector<fs::path> leftovers;
    for (const fs::directory_entry& entry : fs::directory_iterator(extensionsDir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(".staging-", 0) == 0 || name.rfind(".old-", 0) == 0 || name.rfind(".removed-", 0) == 0)
            leftovers.push_back(entry.path());
    }
    for (const fs::path& path : leftovers)
        fs::remove_all(path, ec);
}

std::vector<InstalledPack> listInstalled(const fs::path& extensionsDir)
{
    std::vector<InstalledPack> out;
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator(extensionsDir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.' || !entry.is_directory(ec) || !fs::exists(entry.path() / manifestName, ec))
            continue;
        InstalledPack pack;
        pack.folder = entry.path();
        pack.name = name;
        if (const auto text = readText(entry.path() / manifestName)) {
            const Json manifest = parseJsonc(*text);
            if (manifest.is_object() && manifest.contains("id") && manifest["id"].is_string()) {
                pack.id = manifest["id"].get<std::string>();
                auto field = [&](const char* key, std::string& value) {
                    if (manifest.contains(key) && manifest[key].is_string())
                        value = manifest[key].get<std::string>().substr(0, 400);
                };
                pack.name = pack.id;
                field("name", pack.name);
                field("version", pack.version);
                field("description", pack.description);
            }
        }
        pack.origin = readOrigin(entry.path());
        out.push_back(std::move(pack));
    }
    std::sort(out.begin(), out.end(), [](const InstalledPack& a, const InstalledPack& b) { return a.folder < b.folder; });
    return out;
}

std::optional<InstallOrigin> readOrigin(const fs::path& folder)
{
    const auto text = readText(folder / originName);
    if (!text)
        return std::nullopt;
    const Json origin = parseJsonc(*text);
    if (!origin.is_object())
        return std::nullopt;
    InstallOrigin out{origin.value("kind", std::string()), origin.value("location", std::string())};
    if ((out.kind != "folder" && out.kind != "archive" && out.kind != "git") || out.location.empty())
        return std::nullopt;
    return out;
}

} // namespace cm
