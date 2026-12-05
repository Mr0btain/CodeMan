#pragma once

// Watches a folder tree for changes made outside CodeMan (inotify, FSEvents or ReadDirectoryChangesW, through efsw).
// Changes are collected and reported in batches, as the set of folders whose contents changed, on the UI thread.

#include <filesystem>
#include <functional>
#include <memory>
#include <set>

namespace cm {

class FileWatcher {
public:
    using Poster = std::function<void(std::function<void()>)>;
    /** The folders whose contents changed since the last call */
    using Handler = std::function<void(const std::set<std::filesystem::path>& folders)>;

    /** Starts watching [root] and everything under it; null if it can't */
    static std::unique_ptr<FileWatcher> start(const std::filesystem::path& root, Poster post, Handler handler);
    ~FileWatcher();

    struct Impl;

private:
    explicit FileWatcher(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace cm
