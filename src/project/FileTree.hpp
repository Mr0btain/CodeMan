#pragma once

// The project tree's model: folders load their children the first time they open, and the open ones are flattened
// into rows for a list to show. Refreshing a folder after a change on disk keeps what was open inside it.

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

/** Names left out of the tree and the file index: exact names, or patterns with * ("cmake-build-*", "*.o") */
class Excludes {
public:
    Excludes() = default;
    explicit Excludes(std::vector<std::string> patterns) : patterns_(std::move(patterns)) {}
    bool matches(std::string_view name) const;

private:
    std::vector<std::string> patterns_;
};

/** * matches any run of characters, ? any one; nothing else is special */
bool globMatch(std::string_view pattern, std::string_view text);

class FileTree {
public:
    struct Node {
        std::string name;
        std::filesystem::path path;
        bool directory = false;
        bool expanded = false;
        bool loaded = false;
        int depth = 0;
        Node* parent = nullptr;
        std::vector<std::unique_ptr<Node>> children;
    };

    FileTree(std::filesystem::path root, Excludes excludes = {});

    Node& root() { return *root_; }
    /** The open part of the tree as rows: the root first, then everything under open folders */
    const std::vector<Node*>& rows();

    void setExpanded(Node& node, bool expanded);
    /** Reads [directory]'s children again, keeping open folders open; a no-op for folders not loaded yet */
    void refresh(const std::filesystem::path& directory);
    void setExcludes(Excludes excludes);

    /** The node for [path] if it's loaded */
    Node* find(const std::filesystem::path& path);
    /** Opens the folders down to [path] and returns its node, or null if it isn't in the project */
    Node* reveal(const std::filesystem::path& path);

    /** Paths of the open folders, for the session */
    std::vector<std::string> expandedPaths();
    /** Opens these folders again, for session restore; missing ones are skipped */
    void expandPaths(const std::vector<std::string>& paths);

private:
    void load(Node& node);
    void flatten(Node& node);

    std::unique_ptr<Node> root_;
    Excludes excludes_;
    std::vector<Node*> rows_;
    bool dirty_ = true;
};

/** The project's files, for Go to File: relative paths with forward slashes, found on a worker thread */
class FileIndex {
public:
    struct Result {
        std::string path; // relative
        int score = 0;
        std::vector<int> positions;
    };

    /** Lists every file under [root] that isn't excluded, stopping at [limit] */
    static std::vector<std::string> scan(const std::filesystem::path& root, const Excludes& excludes,
                                         std::size_t limit = 200000);

    void setFiles(std::vector<std::string> files) { files_ = std::move(files); }
    const std::vector<std::string>& files() const { return files_; }
    /** The best [count] matches for [query], best first */
    std::vector<Result> search(std::string_view query, std::size_t count = 50) const;

private:
    std::vector<std::string> files_;
};

} // namespace cm
