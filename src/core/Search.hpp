#pragma once

// Finding text: plain or a regular expression (PCRE2, with its JIT), matching case or not, whole words or not. One
// compiled Matcher is safe to use from many threads at once, which find in files does.

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cm {

struct SearchQuery {
    std::string pattern;
    bool matchCase = false;
    bool wholeWords = false;
    bool regex = false;

    bool operator==(const SearchQuery&) const = default;
};

/** A match: bytes [first, second) */
using MatchRange = std::pair<std::size_t, std::size_t>;

class Matcher {
public:
    /** Null, with [error] saying what's wrong with the pattern, if it doesn't compile or is empty */
    static std::unique_ptr<Matcher> compile(const SearchQuery& query, std::string* error = nullptr);
    ~Matcher();

    /** Matches in [text] from [from] on, in order, at most [limit]; empty matches are skipped */
    std::vector<MatchRange> findAll(std::string_view text, std::size_t limit = std::size_t(-1), std::size_t from = 0) const;
    /** The first match starting at or after [from] */
    std::optional<MatchRange> findNext(std::string_view text, std::size_t from) const;

    /**
     * What [match] in [text] becomes. Plain queries take [replacement] as it is; regular expressions expand $1, ${1},
     * ${name}, $0 and $$, and \n, \t and \\
     */
    std::string expand(std::string_view text, MatchRange match, std::string_view replacement) const;

    const SearchQuery& query() const { return query_; }

private:
    Matcher() = default;
    struct Code;
    std::unique_ptr<Code> code_;
    SearchQuery query_;
};

} // namespace cm
