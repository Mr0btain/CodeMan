#include "FileTree.hpp"

#include "core/Commands.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>
#include <unordered_set>

namespace cm {

namespace fs = std::filesystem;

bool globMatch(std::string_view pattern, std::string_view text)
{
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*')
        ++p;
    return p == pattern.size();
}

bool Excludes::matches(std::string_view name) const
{
    for (const std::string& pattern : patterns_)
        if (pattern.find_first_of("*?") == std::string::npos ? pattern == name : globMatch(pattern, name))
            return true;
    return false;
}

namespace {

std::string pathName(const fs::path& path)
{
    std::string name = path.filename().string();
    return name.empty() ? path.string() : name;
}

std::string folded(std::string text)
{
    for (char& c : text)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

} // namespace

FileTree::FileTree(fs::path root, Excludes excludes) : excludes_(std::move(excludes))
{
    root_ = std::make_unique<Node>();
    root_->path = fs::absolute(root).lexically_normal();
    if (!root_->path.has_filename())
        root_->path = root_->path.parent_path();
    root_->name = pathName(root_->path);
    root_->directory = true;
    root_->expanded = true;
    load(*root_);
}

void FileTree::load(Node& node)
{
    // Keep what was open: by name, since the nodes are made again
    std::unordered_set<std::string> open;
    std::vector<std::unique_ptr<Node>> previous = std::move(node.children);
    for (const auto& child : previous)
        if (child->expanded)
            open.insert(child->name);

    node.children.clear();
    std::error_code ec;
    for (fs::directory_iterator it(node.path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        const fs::path& path = it->path();
        const std::string name = pathName(path);
        if (excludes_.matches(name))
            continue;
        auto child = std::make_unique<Node>();
        child->name = name;
        child->path = path;
        std::error_code typeError;
        child->directory = it->is_directory(typeError);
        child->depth = node.depth + 1;
        child->parent = &node;
        node.children.push_back(std::move(child));
    }
    std::sort(node.children.begin(), node.children.end(), [](const auto& a, const auto& b) {
        if (a->directory != b->directory)
            return a->directory;
        const std::string x = folded(a->name), y = folded(b->name);
        return x != y ? x < y : a->name < b->name;
    });
    node.loaded = true;
    for (auto& child : node.children)
        if (child->directory && open.count(child->name)) {
            // Its old children go too; read them again so changes deeper down show
            child->expanded = true;
            for (auto& old : previous)
                if (old->name == child->name) {
                    child->children = std::move(old->children);
                    for (auto& grandchild : child->children)
                        grandchild->parent = child.get();
                }
            load(*child);
        }
    dirty_ = true;
}

const std::vector<FileTree::Node*>& FileTree::rows()
{
    if (dirty_) {
        rows_.clear();
        rows_.push_back(root_.get());
        if (root_->expanded)
            flatten(*root_);
        dirty_ = false;
    }
    return rows_;
}

void FileTree::flatten(Node& node)
{
    for (auto& child : node.children) {
        rows_.push_back(child.get());
        if (child->directory && child->expanded)
            flatten(*child);
    }
}

void FileTree::setExpanded(Node& node, bool expanded)
{
    if (!node.directory || node.expanded == expanded)
        return;
    node.expanded = expanded;
    if (expanded && !node.loaded)
        load(node);
    dirty_ = true;
}

void FileTree::refresh(const fs::path& directory)
{
    Node* node = find(directory);
    if (node && node->directory && node->loaded)
        load(*node);
}

void FileTree::setExcludes(Excludes excludes)
{
    excludes_ = std::move(excludes);
    load(*root_);
}

FileTree::Node* FileTree::find(const fs::path& path)
{
    const fs::path target = fs::absolute(path).lexically_normal();
    const fs::path relative = target.lexically_relative(root_->path);
    if (relative.empty() || *relative.begin() == "..")
        return nullptr;
    Node* at = root_.get();
    if (relative == ".")
        return at;
    for (const fs::path& part : relative) {
        if (part.empty() || part == ".")
            continue;
        Node* next = nullptr;
        for (auto& child : at->children)
            if (child->name == part.string()) {
                next = child.get();
                break;
            }
        if (!next)
            return nullptr;
        at = next;
    }
    return at;
}

FileTree::Node* FileTree::reveal(const fs::path& path)
{
    const fs::path target = fs::absolute(path).lexically_normal();
    const fs::path relative = target.lexically_relative(root_->path);
    if (relative.empty() || *relative.begin() == "..")
        return nullptr;
    Node* at = root_.get();
    for (const fs::path& part : relative) {
        if (part.empty() || part == ".")
            continue;
        setExpanded(*at, true);
        Node* next = nullptr;
        for (auto& child : at->children)
            if (child->name == part.string()) {
                next = child.get();
                break;
            }
        if (!next)
            return nullptr;
        at = next;
    }
    return at;
}

std::vector<std::string> FileTree::expandedPaths()
{
    std::vector<std::string> paths;
    std::vector<Node*> stack{root_.get()};
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        if (node != root_.get() && node->expanded)
            paths.push_back(node->path.lexically_relative(root_->path).generic_string());
        if (node->expanded)
            for (auto& child : node->children)
                if (child->directory)
                    stack.push_back(child.get());
    }
    return paths;
}

void FileTree::expandPaths(const std::vector<std::string>& paths)
{
    for (const std::string& path : paths)
        if (Node* node = reveal(root_->path / fs::path(path)))
            setExpanded(*node, true);
}

std::vector<std::string> FileIndex::scan(const fs::path& root, const Excludes& excludes, std::size_t limit)
{
    std::vector<std::string> files;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end && files.size() < limit; it.increment(ec)) {
        const std::string name = pathName(it->path());
        std::error_code typeError;
        const bool directory = it->is_directory(typeError);
        if (excludes.matches(name)) {
            if (directory)
                it.disable_recursion_pending();
            continue;
        }
        // Don't follow links to folders: they can loop
        if (directory && it->is_symlink(typeError))
            it.disable_recursion_pending();
        if (!directory)
            files.push_back(it->path().lexically_relative(root).generic_string());
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::vector<FileIndex::Result> FileIndex::search(std::string_view query, std::size_t count) const
{
    std::vector<Result> results;
    for (const std::string& file : files_) {
        FuzzyMatch match = fuzzyMatch(query, file);
        if (match.matched)
            results.push_back({file, match.score, std::move(match.positions)});
    }
    const std::size_t keep = std::min(count, results.size());
    std::partial_sort(results.begin(), results.begin() + std::ptrdiff_t(keep), results.end(),
                      [](const Result& a, const Result& b) { return a.score != b.score ? a.score > b.score : a.path < b.path; });
    results.resize(keep);
    return results;
}

} // namespace cm
