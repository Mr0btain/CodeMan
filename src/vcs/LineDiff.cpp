#include "LineDiff.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_map>

namespace cm {

std::vector<std::string_view> splitLines(std::string_view text)
{
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        const bool last = end == std::string_view::npos;
        if (last)
            end = text.size();
        std::size_t stop = end;
        if (stop > start && text[stop - 1] == '\r')
            --stop;
        lines.push_back(text.substr(start, stop - start));
        start = last ? text.size() : end + 1;
    }
    return lines;
}

namespace {

/** Adds a change for old [a0, a1) replaced by new [b0, b1) */
void addChange(std::vector<LineChange>& out, std::size_t a0, std::size_t a1, std::size_t b0, std::size_t b1)
{
    if (a0 == a1 && b0 == b1)
        return;
    LineChange c;
    c.kind = a0 == a1 ? LineChange::Kind::Added : b0 == b1 ? LineChange::Kind::Deleted : LineChange::Kind::Modified;
    c.line = b0;
    c.count = b1 - b0;
    c.baseLine = a0;
    c.baseCount = a1 - a0;
    out.push_back(c);
}

} // namespace

std::vector<LineChange> diffLines(std::string_view baseText, std::string_view newText, std::size_t maxEdits)
{
    const std::vector<std::string_view> a = splitLines(baseText), b = splitLines(newText);
    // Lines as numbers, so comparing is cheap
    std::unordered_map<std::string_view, std::uint32_t> ids;
    std::vector<std::uint32_t> x, y;
    x.reserve(a.size());
    y.reserve(b.size());
    for (std::string_view line : a)
        x.push_back(ids.emplace(line, std::uint32_t(ids.size())).first->second);
    for (std::string_view line : b)
        y.push_back(ids.emplace(line, std::uint32_t(ids.size())).first->second);

    std::size_t prefix = 0;
    while (prefix < x.size() && prefix < y.size() && x[prefix] == y[prefix])
        ++prefix;
    std::size_t suffix = 0;
    while (suffix < x.size() - prefix && suffix < y.size() - prefix && x[x.size() - 1 - suffix] == y[y.size() - 1 - suffix])
        ++suffix;
    const long n = long(x.size() - prefix - suffix), m = long(y.size() - prefix - suffix);
    std::vector<LineChange> out;
    if (n == 0 && m == 0)
        return out;
    auto X = [&](long i) { return x[prefix + std::size_t(i)]; };
    auto Y = [&](long j) { return y[prefix + std::size_t(j)]; };

    // Myers: V[k] is the furthest x on diagonal k after d edits; each d's V is kept to walk back
    const long maxD = std::min<long>(n + m, long(maxEdits));
    const long offset = maxD + 1;
    std::vector<std::vector<long>> trace;
    std::vector<long> v(std::size_t(2 * offset + 1), 0);
    long found = -1;
    for (long d = 0; d <= maxD && found < 0; ++d) {
        for (long k = -d; k <= d; k += 2) {
            long i;
            if (k == -d || (k != d && v[std::size_t(offset + k - 1)] < v[std::size_t(offset + k + 1)]))
                i = v[std::size_t(offset + k + 1)]; // down: an insertion
            else
                i = v[std::size_t(offset + k - 1)] + 1; // right: a deletion
            long j = i - k;
            while (i < n && j < m && X(i) == Y(j))
                ++i, ++j;
            v[std::size_t(offset + k)] = i;
            if (i >= n && j >= m) {
                found = d;
                break;
            }
        }
        // Only diagonals -d..d are needed to walk back from this round
        trace.emplace_back(v.begin() + (offset - d), v.begin() + (offset + d + 1));
    }
    if (found < 0) {
        // Too different to be worth the search: one change for all of it
        addChange(out, prefix, prefix + std::size_t(n), prefix, prefix + std::size_t(m));
        return out;
    }

    // Walk back from the end, collecting the matched runs (snakes)
    struct Match {
        long i, j, length;
    };
    std::vector<Match> matches;
    long i = n, j = m;
    for (long d = found; d > 0; --d) {
        const std::vector<long>& prevRound = trace[std::size_t(d - 1)];
        auto prev = [&](long k) { return prevRound[std::size_t(k + d - 1)]; }; // diagonals -(d-1)..d-1
        const long k = i - j;
        long prevK;
        if (k == -d || (k != d && prev(k - 1) < prev(k + 1)))
            prevK = k + 1;
        else
            prevK = k - 1;
        const long prevI = prev(prevK);
        const long prevJ = prevI - prevK;
        // The snake after the edit
        const long startI = prevK == k + 1 ? prevI : prevI + 1;
        const long startJ = startI - k;
        if (i > startI)
            matches.push_back({startI, startJ, i - startI});
        i = prevI;
        j = prevJ;
    }
    if (i > 0)
        matches.push_back({0, 0, i}); // the d = 0 snake
    std::reverse(matches.begin(), matches.end());

    // The gaps between matched runs are the changes
    long ai = 0, bj = 0;
    for (const Match& match : matches) {
        addChange(out, prefix + std::size_t(ai), prefix + std::size_t(match.i), prefix + std::size_t(bj),
                  prefix + std::size_t(match.j));
        ai = match.i + match.length;
        bj = match.j + match.length;
    }
    addChange(out, prefix + std::size_t(ai), prefix + std::size_t(n), prefix + std::size_t(bj), prefix + std::size_t(m));
    return out;
}

} // namespace cm
