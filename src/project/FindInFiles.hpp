#pragma once

// Find in Files: searches the project on worker threads. It walks the folders (skipping excluded names and, by
// default, what .gitignore ignores), then several threads read and search the files. Files open in an editor are
// searched as they are there, unsaved changes included, through snapshots of their text.
//
// Results come in batches through a callback called on a worker thread; post them to the UI thread from there.

#include "core/Search.hpp"
#include "core/TextBuffer.hpp"
#include "project/FileTree.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace cm {

struct LineMatch {
    std::size_t line = 0;      // 0-based
    std::size_t offset = 0;    // byte offset in the file's text
    std::size_t length = 0;
    std::size_t column = 0;    // byte offset of the match in lineText
    std::string lineText;      // the line, cut down around the match when it's long
};

struct FileMatches {
    std::filesystem::path path;
    std::vector<LineMatch> matches;
};

struct FindInFilesOptions {
    SearchQuery query;
    /** "*.cpp, *.h": file names to search, empty for all. A leading "!" leaves names out ("!*.min.js") */
    std::string fileMask;
    bool useGitIgnore = true;
    Excludes excludes;
    std::size_t maxMatches = 10000;
    /** Files bigger than this are skipped */
    std::size_t maxFileSize = 16 * 1024 * 1024;
    /** Searched instead of the file on disk: editors' text, by absolute normalized path */
    std::map<std::filesystem::path, TextSnapshot> openFiles;
};

struct FindInFilesSummary {
    std::size_t files = 0;      // searched
    std::size_t matches = 0;
    bool truncated = false;     // stopped at maxMatches
    bool cancelled = false;
    double milliseconds = 0;
};

class FindInFiles {
public:
    FindInFiles() = default;
    ~FindInFiles();
    FindInFiles(const FindInFiles&) = delete;
    FindInFiles& operator=(const FindInFiles&) = delete;

    /**
     * Searches [root] with [matcher], cancelling a search already running. [batch] gets results as they come and
     * [done] once at the end, both on worker threads
     */
    void start(const std::filesystem::path& root, std::shared_ptr<const Matcher> matcher, FindInFilesOptions options,
               std::function<void(std::vector<FileMatches>)> batch, std::function<void(FindInFilesSummary)> done);
    void cancel();
    bool running() const { return running_; }

    /** Searches one text the same way, for tests and for files open in editors */
    static std::vector<LineMatch> searchText(const Matcher& matcher, std::string_view text, std::size_t limit);
    /** Whether [name] passes a mask like "*.cpp, *.h, !*.pb.h" */
    static bool maskAllows(std::string_view mask, std::string_view name);

private:
    std::thread thread_;
    std::shared_ptr<std::atomic<bool>> cancelled_;
    std::atomic<bool> running_{false};
};

} // namespace cm
