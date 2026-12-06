#pragma once

// Downloading a pack's pinned build (a language server, or a debug adapter): the archive a pack names for this platform is fetched with curl
// (on every desktop OS CodeMan supports), checked against its SHA-256, extracted beside it, and only then moved into
// <install root>/<id>/<version>. A failure or a cancel leaves nothing behind, and a half-done install is never found.

#include "ext/Packs.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace cm {

struct InstallProgress {
    std::uint64_t bytes = 0;
    /** The size the pack gives, or 0 */
    std::uint64_t total = 0;
    bool extracting = false;
};

struct InstallResult {
    bool ok = false;
    /** The installed program */
    std::string program;
    std::string error;
};

/**
 * Installs [def]'s download. Blocks for as long as that takes: run it on a thread. [progress] is called on that thread
 * now and then; [cancel] stops it
 */
InstallResult installServer(const LanguageServerDef& def, const std::function<void(const InstallProgress&)>& progress,
                            const std::atomic<bool>& cancel);

/** The same for any pack download: [name] for messages, installed in installFolder([id], [download]) */
InstallResult installDownload(const std::string& name, const std::string& id, const std::optional<PackDownload>& download,
                              const std::function<void(const InstallProgress&)>& progress, const std::atomic<bool>& cancel);

} // namespace cm
