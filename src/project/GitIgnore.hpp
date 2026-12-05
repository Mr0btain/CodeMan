#pragma once

// .gitignore rules, so searching the project skips what git does: build output, downloads, generated files.
//
// Supports what real projects use: comments, "!" to bring a path back, a trailing "/" for folders only, patterns with
// a "/" anchored to their file's folder, "*", "?", "[abc]" and "**". Each folder's .gitignore applies below it, and
// later rules (deeper files, later lines) win.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

class GitIgnore {
public:
    /** Rules from [text], a .gitignore in [base] (a path relative to the project root, "" for the root itself) */
    void add(std::string_view text, std::string_view base);
    /** Reads [folder]/.gitignore if there is one; [base] as for add */
    void addFile(const std::filesystem::path& folder, std::string_view base);

    /**
     * Whether [path] (relative to the root, with "/" separators) is ignored. Leave out a folder whose parent is
     * ignored: like git, nothing inside an ignored folder comes back
     */
    bool ignored(std::string_view path, bool directory) const;

    bool empty() const { return rules_.empty(); }

private:
    struct Rule {
        std::string base;    // folder the rule's file is in, "" or "a/b/"
        std::string pattern; // without "!", the trailing "/" and a leading "/"
        bool negate = false;
        bool directoryOnly = false;
        bool anchored = false; // has a "/" in it: matched against the path from base, not just the name
    };
    std::vector<Rule> rules_;
};

/** git's wildcard match: "*" and "?" don't cross "/", "**" does, "[...]" is a set */
bool gitGlobMatch(std::string_view pattern, std::string_view text);

} // namespace cm
