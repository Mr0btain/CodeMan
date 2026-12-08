#pragma once
// Installing packs into the user's extensions folder, from a folder, a .cmx archive (a zip) or a git URL; and taking
// them out. In two steps: stage() copies the pack into a hidden folder beside the others and checks its manifest,
// without loading anything from it, so the user can be asked first (what it is, what it asks for, whether it
// replaces one); commit() then moves it into place. No UI here: the workbench runs stage() on a thread of its own.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cm {

class Process;

/** Where a pack was installed from, kept in its folder so Update can go back there */
struct InstallOrigin {
    /** "folder", "archive" or "git" */
    std::string kind;
    /** The folder's or archive's absolute path, or the URL */
    std::string location;
};

struct InstallLimits {
    /** All its files, unpacked */
    std::uintmax_t bytes = 512ull * 1024 * 1024;
    std::size_t files = 20000;
    /** For the git clone */
    int seconds = 300;
};

/** A stage() in progress, which another thread can cancel */
class InstallJob {
public:
    void cancel();
    bool cancelled() const { return cancelled_; }
    /** The program it's waiting for (git), for cancel() to stop; set by stage() */
    void running(Process* process);

private:
    std::atomic<bool> cancelled_{false};
    std::mutex mutex_;
    Process* process_ = nullptr;
};

/** A pack copied in beside the others, checked, and not yet in place */
struct StagedPack {
    /** The hidden folder it's in, which discard() and commit() remove */
    std::filesystem::path staging;
    /** The pack: the one with its codeman-extension.json */
    std::filesystem::path dir;
    InstallOrigin origin;
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    /** A code extension: its "main" */
    bool code = false;
    std::vector<std::string> permissions;
    /**
     * What it brings that can do anything CodeMan can, outside the sandbox: grammar libraries (native code CodeMan
     * loads), and the language servers and debug adapters it starts. Said to the user before it's installed
     */
    std::vector<std::string> native;
    /** Languages, servers, adapters or a grammar: CodeMan reads those when it starts, so they need a restart */
    bool needsRestart = false;
};

/** Where [source] says to install from: "https://..." or "git@host:path" is git, a .cmx file an archive, else a folder */
std::optional<InstallOrigin> originOf(const std::string& source, std::string& error);

/**
 * Copies the pack at [origin] into a new hidden folder in [extensionsDir] and checks its manifest. The pack can be
 * the archive's or the folder's top, or the one folder in it. Symbolic links, more than [limits], an id that can't be
 * a folder's name, or a manifest that's wrong are errors, and nothing is left behind
 */
std::optional<StagedPack> stage(const InstallOrigin& origin, const std::filesystem::path& extensionsDir,
                                std::string& error, InstallJob* job = nullptr, const InstallLimits& limits = {});

/** The installed pack with [staged]'s id, if there is one: what commit() would replace */
std::optional<std::filesystem::path> installedFolder(const std::filesystem::path& extensionsDir, const std::string& id);

/**
 * Moves [staged] into [extensionsDir]/<id>, in place of the one there (which goes), and records where it came from.
 * The folder, or nothing with [error]
 */
std::optional<std::filesystem::path> commit(const StagedPack& staged, const std::filesystem::path& extensionsDir,
                                            std::string& error);

/** Removes what stage() made, when it isn't to be installed */
void discard(const StagedPack& staged);

/**
 * Takes the pack [id] out of [extensionsDir]. Moved aside first, so it's gone from the list even if a file in it
 * can't be deleted yet (a grammar library Windows has loaded): cleanUp() finishes the job at the next start
 */
bool uninstall(const std::filesystem::path& extensionsDir, const std::string& id, std::string& error);

/** Takes the pack folder [folder] (one directly in [extensionsDir]) out: for one whose manifest can't be read */
bool uninstallFolder(const std::filesystem::path& extensionsDir, const std::filesystem::path& folder, std::string& error);

/** A pack folder in the extensions folder, as its manifest says, whether it loads or not */
struct InstalledPack {
    std::filesystem::path folder;
    /** Empty when its manifest can't be read */
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    std::optional<InstallOrigin> origin;
};

/** The packs in [extensionsDir], by folder name; not the hidden ones the installer uses */
std::vector<InstalledPack> listInstalled(const std::filesystem::path& extensionsDir);

/** Removes what an install or a removal left behind (a crash, a locked file); before the packs are loaded */
void cleanUp(const std::filesystem::path& extensionsDir);

/** Where the pack in [folder] was installed from; nothing for a pack put there by hand */
std::optional<InstallOrigin> readOrigin(const std::filesystem::path& folder);

/** An id that can be a folder's name: lowercase letters, digits, '.', '-' and '_', starting with a letter or digit */
bool installableId(const std::string& id);

} // namespace cm
