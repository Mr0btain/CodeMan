#include "Commands.hpp"

#include <algorithm>
#include <cctype>

namespace cm {

void CommandRegistry::add(Command command)
{
    for (Command& existing : commands_)
        if (existing.id == command.id) {
            existing = std::move(command);
            return;
        }
    commands_.push_back(std::move(command));
}

const Command* CommandRegistry::find(std::string_view id) const
{
    for (const Command& command : commands_)
        if (command.id == id)
            return &command;
    return nullptr;
}

bool CommandRegistry::isEnabled(std::string_view id) const
{
    const Command* command = find(id);
    return command && command->run && (!command->enabled || command->enabled());
}

bool CommandRegistry::run(std::string_view id) const
{
    if (!isEnabled(id))
        return false;
    // A copy: the command may replace itself or others while it runs
    const std::function<void()> action = find(id)->run;
    action();
    return true;
}

namespace {

char lower(char c) { return char(std::tolower(static_cast<unsigned char>(c))); }

bool isSeparator(char c) { return c == '/' || c == '\\' || c == '_' || c == '-' || c == '.' || c == ' ' || c == ':'; }

/** A good place for a match to start: the beginning, after a separator, or a camelCase hump */
bool isWordStart(std::string_view text, std::size_t i)
{
    if (i == 0)
        return true;
    const char before = text[i - 1];
    if (isSeparator(before))
        return true;
    return std::isupper(static_cast<unsigned char>(text[i])) && std::islower(static_cast<unsigned char>(before));
}

} // namespace

FuzzyMatch fuzzyMatch(std::string_view query, std::string_view text)
{
    FuzzyMatch result;
    if (query.empty()) {
        result.matched = true;
        return result;
    }
    // Spaces in the query only separate words
    std::string needle;
    for (char c : query)
        if (c != ' ')
            needle += lower(c);
    if (needle.empty()) {
        result.matched = true;
        return result;
    }

    const std::size_t nameStart = [&] {
        const std::size_t slash = text.find_last_of("/\\");
        return slash == std::string_view::npos ? 0 : slash + 1;
    }();

    // Greedy from the right end of the file name first: prefer matches in the name. Then improve: for each query
    // character, take the best-scoring position that still leaves room for the rest. Texts here are short (paths,
    // titles), so a simple dynamic program over (query index, text index) is fine
    const std::size_t n = needle.size(), m = text.size();
    if (n > m)
        return result;
    constexpr int none = -1000000;
    // best[i][j]: best score matching needle[0..i] with needle[i] at text[j]
    std::vector<int> best(n * m, none);
    std::vector<int> from(n * m, -1);
    auto charScore = [&](std::size_t j, bool consecutive) {
        int s = 1;
        if (isWordStart(text, j))
            s += 8;
        if (consecutive)
            s += 6;
        if (j >= nameStart)
            s += 3;
        return s;
    };
    for (std::size_t j = 0; j < m; ++j)
        if (lower(text[j]) == needle[0])
            best[j] = charScore(j, false) - int(j >= nameStart ? 0 : 1);
    for (std::size_t i = 1; i < n; ++i) {
        int runningBest = none, runningFrom = -1;
        for (std::size_t j = i; j < m; ++j) {
            // The best previous match strictly before j-1 (not consecutive)
            if (j >= 2 && best[(i - 1) * m + j - 2] > runningBest) {
                runningBest = best[(i - 1) * m + j - 2];
                runningFrom = int(j - 2);
            }
            if (lower(text[j]) != needle[i])
                continue;
            const int consecutive = best[(i - 1) * m + j - 1];
            const int viaConsecutive = consecutive > none ? consecutive + charScore(j, true) : none;
            // A gap costs a little
            const int viaGap = runningBest > none ? runningBest + charScore(j, false) - 1 : none;
            if (viaConsecutive >= viaGap && viaConsecutive > none) {
                best[i * m + j] = viaConsecutive;
                from[i * m + j] = int(j - 1);
            } else if (viaGap > none) {
                best[i * m + j] = viaGap;
                from[i * m + j] = runningFrom;
            }
        }
    }
    int bestScore = none, bestEnd = -1;
    for (std::size_t j = n - 1; j < m; ++j)
        if (best[(n - 1) * m + j] > bestScore) {
            bestScore = best[(n - 1) * m + j];
            bestEnd = int(j);
        }
    if (bestEnd < 0)
        return result;
    result.matched = true;
    // Shorter texts win ties: "main.cpp" over "main_window_controller.cpp"
    result.score = bestScore * 10 - int(m - nameStart);
    result.positions.resize(n);
    int j = bestEnd;
    for (std::size_t i = n; i-- > 0;) {
        result.positions[i] = j;
        j = from[i * m + std::size_t(j)];
    }
    return result;
}

} // namespace cm
