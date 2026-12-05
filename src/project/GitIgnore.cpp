#include "GitIgnore.hpp"

#include <fstream>
#include <sstream>
#include <vector>

namespace cm {

namespace {

/** Matches one "[...]" set at pattern[p] against c; advances p past it. False if the set is malformed */
bool matchSet(std::string_view pattern, std::size_t& p, char c, bool& matched)
{
    std::size_t i = p + 1;
    bool negate = false;
    if (i < pattern.size() && (pattern[i] == '!' || pattern[i] == '^')) {
        negate = true;
        ++i;
    }
    bool found = false;
    bool first = true;
    while (i < pattern.size() && (pattern[i] != ']' || first)) {
        first = false;
        char lo = pattern[i];
        if (lo == '\\' && i + 1 < pattern.size())
            lo = pattern[++i];
        char hi = lo;
        if (i + 2 < pattern.size() && pattern[i + 1] == '-' && pattern[i + 2] != ']') {
            hi = pattern[i + 2];
            i += 2;
        }
        if (c >= lo && c <= hi)
            found = true;
        ++i;
    }
    if (i >= pattern.size())
        return false;
    p = i + 1;
    matched = found != negate;
    return true;
}

/**
 * Matching with failures remembered by (pattern position, text position), so a pattern full of wildcards costs
 * O(pattern x text) at most instead of backtracking without end: .gitignore files come with the repository
 */
struct Glob {
    std::string_view pattern;
    std::string_view text;
    std::vector<bool> failed; // (pattern.size() + 1) * (text.size() + 1)

    bool at(std::size_t p, std::size_t t)
    {
        const std::size_t key = p * (text.size() + 1) + t;
        if (failed[key])
            return false;
        if (match(p, t))
            return true;
        failed[key] = true;
        return false;
    }
    bool match(std::size_t p, std::size_t t);
};

bool Glob::match(std::size_t p, std::size_t t)
{
    while (p < pattern.size()) {
        const char c = pattern[p];
        if (c == '*') {
            const bool doubleStar = p + 1 < pattern.size() && pattern[p + 1] == '*';
            if (doubleStar) {
                // "**/" matches zero or more folders; a trailing "**" matches everything left
                std::size_t next = p + 2;
                if (next < pattern.size() && pattern[next] == '/')
                    ++next;
                if (next >= pattern.size())
                    return true;
                for (std::size_t k = t; k <= text.size(); ++k)
                    if ((k == t || text[k - 1] == '/') && at(next, k))
                        return true;
                return false;
            }
            for (std::size_t k = t; k <= text.size(); ++k) {
                if (at(p + 1, k))
                    return true;
                if (k < text.size() && text[k] == '/')
                    return false;
            }
            return false;
        }
        if (t >= text.size())
            return false;
        if (c == '?') {
            if (text[t] == '/')
                return false;
            ++p;
            ++t;
            continue;
        }
        if (c == '[') {
            bool matched = false;
            std::size_t q = p;
            if (matchSet(pattern, q, text[t], matched)) {
                if (!matched || text[t] == '/')
                    return false;
                p = q;
                ++t;
                continue;
            }
        }
        if (c == '\\' && p + 1 < pattern.size()) {
            if (pattern[p + 1] != text[t])
                return false;
            p += 2;
            ++t;
            continue;
        }
        if (c != text[t])
            return false;
        ++p;
        ++t;
    }
    return t == text.size();
}

} // namespace

bool gitGlobMatch(std::string_view pattern, std::string_view text)
{
    // Paths and patterns past these lengths aren't real; don't spend memory on them
    if (pattern.size() > 1024 || text.size() > 8192)
        return false;
    Glob glob{pattern, text, std::vector<bool>((pattern.size() + 1) * (text.size() + 1), false)};
    return glob.at(0, 0);
}

void GitIgnore::add(std::string_view text, std::string_view base)
{
    std::string prefix(base);
    if (!prefix.empty() && prefix.back() != '/')
        prefix += '/';
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(start, end - start));
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // Trailing spaces don't count unless escaped
        while (!line.empty() && line.back() == ' ' && !(line.size() > 1 && line[line.size() - 2] == '\\'))
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        Rule rule;
        rule.base = prefix;
        if (line[0] == '!') {
            rule.negate = true;
            line.erase(0, 1);
        } else if (line[0] == '\\' && line.size() > 1 && (line[1] == '#' || line[1] == '!')) {
            line.erase(0, 1);
        }
        if (!line.empty() && line.back() == '/') {
            rule.directoryOnly = true;
            line.pop_back();
        }
        if (line.empty())
            continue;
        if (line.find('/') != std::string::npos) {
            rule.anchored = true;
            if (line[0] == '/')
                line.erase(0, 1);
        }
        rule.pattern = std::move(line);
        rules_.push_back(std::move(rule));
        if (end == text.size())
            break;
    }
}

void GitIgnore::addFile(const std::filesystem::path& folder, std::string_view base)
{
    std::ifstream in(folder / ".gitignore", std::ios::binary);
    if (!in)
        return;
    std::stringstream text;
    text << in.rdbuf();
    add(text.str(), base);
}

bool GitIgnore::ignored(std::string_view path, bool directory) const
{
    bool ignored = false;
    const std::size_t slash = path.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    for (const Rule& rule : rules_) {
        // A rule can only flip the answer: an ignore rule matters while not ignored, a "!" rule while ignored
        if (rule.negate != ignored)
            continue;
        if (rule.directoryOnly && !directory)
            continue;
        if (path.substr(0, rule.base.size()) != rule.base)
            continue;
        const std::string_view relative = path.substr(rule.base.size());
        const bool match = rule.anchored ? gitGlobMatch(rule.pattern, relative) : gitGlobMatch(rule.pattern, name);
        if (match)
            ignored = !rule.negate;
    }
    return ignored;
}

} // namespace cm
