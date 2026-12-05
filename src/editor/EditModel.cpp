#include "EditModel.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace cm {

namespace {

using Clock = std::chrono::steady_clock;

/** Typing within this long of the last keystroke joins its undo step */
constexpr auto groupPause = std::chrono::milliseconds(1500);
/** How far bracket matching looks */
constexpr std::size_t bracketScanLimit = 256 * 1024;

bool isContinuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
bool isWordChar(char c)
{
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_' || u >= 0x80;
}
bool isBlank(char c) { return c == ' ' || c == '\t'; }
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/** 0 word, 1 blank, 2 line break, 3 anything else */
int charClass(char c)
{
    if (isWordChar(c))
        return 0;
    if (isBlank(c))
        return 1;
    if (c == '\n' || c == '\r' || c == '\0')
        return 2;
    return 3;
}

std::string leadingBlanks(std::string_view text)
{
    std::size_t n = 0;
    while (n < text.size() && isBlank(text[n]))
        ++n;
    return std::string(text.substr(0, n));
}

/** [text] with every line break made [newline] */
std::string withLineEnds(std::string_view text, std::string_view newline)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
            continue;
        if (text[i] == '\n')
            out += newline;
        else
            out += text[i];
    }
    return out;
}

std::vector<std::string> splitLines(std::string_view text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = text.find('\n', start);
        std::string line(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    return lines;
}

} // namespace

LanguageConfig languageConfigFor(std::string_view language)
{
    LanguageConfig config;
    if (language == "C++" || language == "C" || language == "Java" || language == "Kotlin" || language == "JavaScript" ||
        language == "TypeScript" || language == "Rust" || language == "Go" || language == "C#") {
        config.lineComment = "//";
        config.blockCommentStart = "/*";
        config.blockCommentEnd = "*/";
    } else if (language == "CMake" || language == "Python" || language == "Shell" || language == "YAML" ||
               language == "TOML") {
        config.lineComment = "#";
    } else if (language == "JSON") {
        config.lineComment = "//"; // JSON with comments, like CodeMan's own settings
        config.blockCommentStart = "/*";
        config.blockCommentEnd = "*/";
    }
    return config;
}

EditModel::EditModel() { selections_.push_back({}); }

void EditModel::setText(std::string text)
{
    buffer_ = TextBuffer(std::move(text));
    selections_.assign(1, Selection{});
    primary_ = 0;
    clearUndo();
    extendHistory_.clear();
    notifySelection();
}

void EditModel::clearUndo()
{
    undo_.clear();
    redo_.clear();
    groupOpen_ = false;
}

// --- Selections ---

void EditModel::setSelections(std::vector<Selection> selections, std::size_t primary)
{
    if (selections.empty())
        selections.push_back(Selection::at(primary_ < selections_.size() ? selections_[primary_].caret : 0));
    const std::size_t length = buffer_.length();
    for (Selection& s : selections) {
        s.anchor = std::min(s.anchor, length);
        s.caret = std::min(s.caret, length);
    }
    primary = std::min(primary, selections.size() - 1);
    const Selection primarySelection = selections[primary];

    std::stable_sort(selections.begin(), selections.end(),
                     [](const Selection& a, const Selection& b) { return a.from() < b.from(); });
    std::vector<Selection> merged;
    std::size_t newPrimary = 0;
    for (const Selection& s : selections) {
        const bool isPrimary = s.anchor == primarySelection.anchor && s.caret == primarySelection.caret;
        if (!merged.empty()) {
            Selection& last = merged.back();
            const bool overlap = s.from() < last.to() || (s.from() == last.to() && (s.empty() || last.empty()));
            if (overlap) {
                // Keep the direction of the one that was there first
                const std::size_t from = last.from(), to = std::max(last.to(), s.to());
                last = last.caret >= last.anchor ? Selection::range(from, to) : Selection::range(to, from);
                if (isPrimary)
                    newPrimary = merged.size() - 1;
                continue;
            }
        }
        if (isPrimary)
            newPrimary = merged.size();
        merged.push_back(s);
    }
    selections_ = std::move(merged);
    primary_ = newPrimary;
    groupOpen_ = false;
    if (!keepExtendHistory_)
        extendHistory_.clear();
    notifySelection();
}

void EditModel::setCaret(std::size_t offset, bool extend)
{
    const Selection p = primary();
    setSelections({Selection::range(extend ? p.anchor : offset, offset)});
}

void EditModel::addSelection(Selection selection)
{
    std::vector<Selection> all = selections_;
    all.push_back(selection);
    setSelections(std::move(all), all.size() - 1);
}

bool EditModel::hasSelection() const
{
    return std::any_of(selections_.begin(), selections_.end(), [](const Selection& s) { return !s.empty(); });
}

void EditModel::notifySelection()
{
    if (selectionChanged)
        selectionChanged();
}

// --- Applying edits ---

void EditModel::replaceRaw(std::size_t offset, std::size_t count, std::string_view text)
{
    if (beforeChange)
        beforeChange(offset, count, text);
    TextChange change{offset, buffer_.text(offset, count), std::string(text)};
    buffer_.replace(offset, count, text);
    if (afterChange)
        afterChange(change);
}

std::size_t EditModel::mapOffset(std::size_t offset, const std::vector<TextEdit>& edits, bool after)
{
    std::ptrdiff_t delta = 0;
    for (const TextEdit& e : edits) {
        if (e.from == offset && e.to == offset) {
            if (after)
                delta += std::ptrdiff_t(e.text.size());
            continue;
        }
        if (e.from >= offset)
            break;
        if (e.to <= offset) {
            delta += std::ptrdiff_t(e.text.size()) - std::ptrdiff_t(e.to - e.from);
            continue;
        }
        // Inside a replaced range: to its start, or past its new text
        return std::size_t(std::ptrdiff_t(e.from) + delta + (after ? std::ptrdiff_t(e.text.size()) : 0));
    }
    return std::size_t(std::ptrdiff_t(offset) + delta);
}

void EditModel::apply(std::vector<TextEdit> edits, std::vector<Selection> after, Group group)
{
    if (readOnly)
        return;
    std::sort(edits.begin(), edits.end(), [](const TextEdit& a, const TextEdit& b) { return a.from < b.from; });
    const std::size_t length = buffer_.length();
    for (TextEdit& e : edits) {
        e.from = std::min(e.from, length);
        e.to = std::clamp(e.to, e.from, length);
    }
    if (after.empty()) {
        for (const Selection& s : selections_) {
            if (s.empty()) {
                after.push_back(Selection::at(mapOffset(s.caret, edits, true)));
            } else {
                const std::size_t from = mapOffset(s.from(), edits, false), to = mapOffset(s.to(), edits, true);
                after.push_back(s.caret >= s.anchor ? Selection::range(from, to) : Selection::range(to, from));
            }
        }
    }

    Transaction t;
    t.before = selections_;
    t.primaryBefore = primary_;
    // Last first, so the earlier edits' offsets still hold
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        if (it->from == it->to && it->text.empty())
            continue;
        t.changes.push_back({it->from, buffer_.text(it->from, it->to - it->from), it->text});
        replaceRaw(it->from, it->to - it->from, it->text);
    }

    const std::size_t primary = std::min(primary_, after.size() - 1);
    const auto now = Clock::now();
    const bool joins = group != Group::None && groupOpen_ && !undo_.empty() && undo_.back().group == group &&
                       now - lastEdit_ < groupPause;
    setSelections(std::move(after), primary);
    if (t.changes.empty())
        return; // only the carets moved (typing over a closing bracket)

    if (joins) {
        Transaction& last = undo_.back();
        last.changes.insert(last.changes.end(), t.changes.begin(), t.changes.end());
        last.after = selections_;
        last.primaryAfter = primary_;
        last.id = nextId_++;
    } else {
        t.after = selections_;
        t.primaryAfter = primary_;
        t.group = group;
        t.id = nextId_++;
        undo_.push_back(std::move(t));
    }
    redo_.clear();
    groupOpen_ = group != Group::None;
    lastEdit_ = now;
}

void EditModel::applySteps(std::vector<Step> steps, Group group)
{
    // One step per selection, in order; a step reaching into the one before it is cut back
    std::size_t floor = 0;
    for (Step& s : steps) {
        s.edit.from = std::max(s.edit.from, floor);
        s.edit.to = std::max(s.edit.to, s.edit.from);
        floor = s.edit.to;
    }
    std::vector<Selection> after;
    std::ptrdiff_t shift = 0;
    std::vector<TextEdit> edits;
    for (Step& s : steps) {
        const std::ptrdiff_t base = std::ptrdiff_t(s.edit.from) + shift;
        after.push_back(Selection::range(std::size_t(std::max<std::ptrdiff_t>(0, base + s.anchor)),
                                         std::size_t(std::max<std::ptrdiff_t>(0, base + s.caret))));
        shift += std::ptrdiff_t(s.edit.text.size()) - std::ptrdiff_t(s.edit.to - s.edit.from);
        edits.push_back(std::move(s.edit));
    }
    apply(std::move(edits), std::move(after), group);
}

// --- Undo ---

void EditModel::undo()
{
    if (undo_.empty() || readOnly)
        return;
    Transaction t = std::move(undo_.back());
    undo_.pop_back();
    for (auto it = t.changes.rbegin(); it != t.changes.rend(); ++it)
        replaceRaw(it->offset, it->inserted.size(), it->removed);
    setSelections(t.before, t.primaryBefore);
    redo_.push_back(std::move(t));
}

void EditModel::redo()
{
    if (redo_.empty() || readOnly)
        return;
    Transaction t = std::move(redo_.back());
    redo_.pop_back();
    for (const TextChange& c : t.changes)
        replaceRaw(c.offset, c.removed.size(), c.inserted);
    setSelections(t.after, t.primaryAfter);
    undo_.push_back(std::move(t));
}

// --- Helpers ---

std::size_t EditModel::columnOf(std::size_t offset) const
{
    const std::size_t start = buffer_.lineStart(buffer_.lineOf(offset));
    const std::string text = buffer_.text(start, offset - start);
    std::size_t column = 0;
    for (char c : text) {
        if (c == '\t')
            column = (column / std::size_t(tabSize) + 1) * std::size_t(tabSize);
        else if (!isContinuation(c))
            ++column;
    }
    return column;
}

std::size_t EditModel::offsetAtColumn(std::size_t line, float target) const
{
    const std::size_t start = buffer_.lineStart(line);
    const std::string text = buffer_.lineText(line);
    std::size_t column = 0, i = 0;
    while (i < text.size()) {
        const std::size_t next = text[i] == '\t' ? (column / std::size_t(tabSize) + 1) * std::size_t(tabSize) : column + 1;
        // Past the middle of this character: the caret goes after it
        if (target * 2 < float(column + next))
            break;
        column = next;
        ++i;
        while (i < text.size() && isContinuation(text[i]))
            ++i;
    }
    return start + i;
}

std::string EditModel::indentationOf(std::size_t line) const { return leadingBlanks(buffer_.lineText(line)); }

std::string EditModel::indentUnit() const { return insertSpaces ? std::string(std::size_t(tabSize), ' ') : "\t"; }

std::size_t EditModel::stepCodepoint(std::size_t offset, int direction) const
{
    const std::size_t length = buffer_.length();
    if (direction < 0) {
        if (offset == 0)
            return 0;
        std::size_t at = offset - 1;
        while (at > 0 && isContinuation(buffer_.at(at)))
            --at;
        if (at > 0 && buffer_.at(at) == '\n' && buffer_.at(at - 1) == '\r')
            --at;
        return at;
    }
    if (offset >= length)
        return length;
    if (buffer_.at(offset) == '\r' && buffer_.at(offset + 1) == '\n')
        return offset + 2;
    std::size_t at = offset + 1;
    while (at < length && isContinuation(buffer_.at(at)))
        ++at;
    return at;
}

std::size_t EditModel::stepWord(std::size_t offset, int direction) const
{
    const std::size_t length = buffer_.length();
    std::size_t at = offset;
    if (direction < 0) {
        // A line break is a stop of its own
        if (at > 0 && (buffer_.at(at - 1) == '\n'))
            return stepCodepoint(at, -1);
        while (at > 0 && isBlank(buffer_.at(at - 1)))
            --at;
        if (at > 0 && buffer_.at(at - 1) != '\n') {
            const int kind = charClass(buffer_.at(at - 1));
            while (at > 0 && charClass(buffer_.at(at - 1)) == kind)
                --at;
        }
        return at;
    }
    if (at < length && (buffer_.at(at) == '\n' || buffer_.at(at) == '\r'))
        return stepCodepoint(at, 1);
    while (at < length && isBlank(buffer_.at(at)))
        ++at;
    if (at < length && buffer_.at(at) != '\n' && buffer_.at(at) != '\r') {
        const int kind = charClass(buffer_.at(at));
        while (at < length && charClass(buffer_.at(at)) == kind)
            ++at;
    }
    return at;
}

bool EditModel::isCloser(char c) const
{
    const std::size_t i = language.brackets.find(c);
    return c != '\0' && i != std::string::npos && i % 2 == 1;
}

char EditModel::closerOf(char open) const
{
    const std::size_t i = language.brackets.find(open);
    if (open != '\0' && i != std::string::npos && i % 2 == 0 && i + 1 < language.brackets.size())
        return language.brackets[i + 1];
    if (open != '\0' && language.quotes.find(open) != std::string::npos)
        return open;
    return '\0';
}

std::vector<std::pair<std::size_t, std::size_t>> EditModel::selectedLineRuns() const
{
    std::vector<std::pair<std::size_t, std::size_t>> runs;
    for (const Selection& s : selections_) {
        const std::size_t first = buffer_.lineOf(s.from());
        std::size_t last = buffer_.lineOf(s.to());
        // A selection ending at a line's start doesn't take that line
        if (last > first && s.to() == buffer_.lineStart(last))
            --last;
        if (!runs.empty() && first <= runs.back().second + 1)
            runs.back().second = std::max(runs.back().second, last);
        else
            runs.push_back({first, last});
    }
    return runs;
}

std::string EditModel::selectedText() const
{
    std::string out;
    bool first = true;
    for (const Selection& s : selections_) {
        if (s.empty())
            continue;
        if (!first)
            out += '\n';
        out += buffer_.text(s.from(), s.to() - s.from());
        first = false;
    }
    return out;
}

// --- Typing ---

void EditModel::type(std::string_view text)
{
    if (text.empty() || readOnly)
        return;
    std::vector<Step> steps;
    for (const Selection& s : selections_) {
        const std::ptrdiff_t size = std::ptrdiff_t(text.size());
        if (autoClose && text.size() == 1) {
            const char c = text[0];
            const char close = closerOf(c);
            const bool isQuote = language.quotes.find(c) != std::string::npos;
            if (!s.empty() && close) {
                // Typing a bracket or quote around a selection wraps it
                const std::string inner = buffer_.text(s.from(), s.to() - s.from());
                const std::ptrdiff_t n = std::ptrdiff_t(inner.size());
                steps.push_back({{s.from(), s.to(), std::string(1, c) + inner + close},
                                 s.caret >= s.anchor ? 1 : 1 + n, s.caret >= s.anchor ? 1 + n : 1});
                continue;
            }
            if (s.empty()) {
                const char next = buffer_.at(s.caret);
                const char previous = s.caret > 0 ? buffer_.at(s.caret - 1) : '\0';
                if ((isCloser(c) || isQuote) && next == c) {
                    steps.push_back({{s.caret, s.caret, {}}, 1, 1}); // type over it
                    continue;
                }
                const bool openSpace = next == '\0' || isSpace(next) || isCloser(next) || next == ';' || next == ',';
                if (close && !isQuote && openSpace) {
                    steps.push_back({{s.caret, s.caret, std::string{c, close}}, 1, 1});
                    continue;
                }
                if (isQuote && openSpace && !isWordChar(previous) && previous != c) {
                    steps.push_back({{s.caret, s.caret, std::string{c, c}}, 1, 1});
                    continue;
                }
                // A closing brace typed on a blank line goes one level out
                if (isCloser(c) && c == '}') {
                    const std::size_t line = buffer_.lineOf(s.caret);
                    const std::size_t start = buffer_.lineStart(line);
                    const std::string before = buffer_.text(start, s.caret - start);
                    if (!before.empty() && before.find_first_not_of(" \t") == std::string::npos) {
                        std::string indent = before;
                        if (indent.back() == '\t')
                            indent.pop_back();
                        else
                            indent.erase(indent.size() - std::min(indent.size(), std::size_t(tabSize)));
                        const std::ptrdiff_t n = std::ptrdiff_t(indent.size()) + 1;
                        steps.push_back({{start, s.caret, indent + "}"}, n, n});
                        continue;
                    }
                }
            }
        }
        steps.push_back({{s.from(), s.to(), std::string(text)}, size, size});
    }
    applySteps(std::move(steps), Group::Typing);
}

void EditModel::insert(std::string_view text)
{
    std::vector<Step> steps;
    const std::ptrdiff_t n = std::ptrdiff_t(text.size());
    for (const Selection& s : selections_)
        steps.push_back({{s.from(), s.to(), std::string(text)}, n, n});
    applySteps(std::move(steps), Group::None);
}

void EditModel::paste(std::string_view raw, bool wholeLine)
{
    const std::string text = withLineEnds(raw, newline);
    if (selections_.size() > 1) {
        std::string_view trimmed = raw;
        if (!trimmed.empty() && trimmed.back() == '\n')
            trimmed.remove_suffix(1);
        std::vector<std::string> lines = splitLines(trimmed);
        if (lines.size() == selections_.size()) {
            std::vector<Step> steps;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const Selection& s = selections_[i];
                const std::ptrdiff_t n = std::ptrdiff_t(lines[i].size());
                steps.push_back({{s.from(), s.to(), std::move(lines[i])}, n, n});
            }
            applySteps(std::move(steps), Group::None);
            return;
        }
    }
    if (wholeLine && !hasSelection()) {
        // A line copied without a selection goes in above the caret's line, and the caret stays put
        std::vector<Step> steps;
        std::size_t lastLine = std::size_t(-1);
        for (const Selection& s : selections_) {
            const std::size_t line = buffer_.lineOf(s.caret);
            const std::size_t start = buffer_.lineStart(line);
            if (line == lastLine) {
                steps.push_back({{s.caret, s.caret, {}}, 0, 0});
                continue;
            }
            std::string insertText = text;
            if (insertText.empty() || insertText.back() != '\n')
                insertText += newline;
            const std::ptrdiff_t caret = std::ptrdiff_t(insertText.size() + (s.caret - start));
            steps.push_back({{start, start, insertText}, caret, caret});
            lastLine = line;
        }
        applySteps(std::move(steps), Group::None);
        return;
    }
    insert(text);
}

void EditModel::enter()
{
    if (readOnly)
        return;
    const IndentOf current = [this](std::size_t line) { return indentationOf(line); };
    std::vector<Step> steps;
    for (const Selection& s : selections_) {
        const std::size_t line = buffer_.lineOf(s.from());
        const std::size_t start = buffer_.lineStart(line);
        const std::string before = buffer_.text(start, s.from() - start);
        std::string indent = leadingBlanks(before);
        // Blanks after the caret would start the new line; drop them
        std::size_t to = s.to();
        while (to < buffer_.length() && isBlank(buffer_.at(to)))
            ++to;
        const std::size_t lastSolid = before.find_last_not_of(" \t");
        const char opener = lastSolid == std::string::npos ? '\0' : before[lastSolid];
        const char close = closerOf(opener);
        const bool opens = close && language.quotes.find(opener) == std::string::npos;
        const std::size_t end = buffer_.lineEnd(line);
        const bool rest = to < end && buffer_.at(to) != '\r';
        std::optional<std::string> smart;
        if (smartIndent)
            smart = smartIndent(s.from(), rest ? to : std::string::npos, current);
        std::string text = newline;
        std::ptrdiff_t caret;
        if (opens && buffer_.at(to) == close) {
            // {|} becomes three lines: the caret on the middle one, the closer on the last
            std::optional<std::string> inner = smartIndent ? smartIndent(s.from(), std::string::npos, current) : std::nullopt;
            text += inner ? *inner : indent + indentUnit();
            caret = std::ptrdiff_t(text.size());
            text += newline + (smart ? *smart : indent);
        } else {
            text += smart ? *smart : opens ? indent + indentUnit() : indent;
            caret = std::ptrdiff_t(text.size());
        }
        // A line of only blanks before the caret keeps none of them (the new line gets the indentation)
        const std::size_t from = lastSolid == std::string::npos ? start : s.from();
        steps.push_back({{from, to, text}, caret, caret});
    }
    breakUndoGroup();
    applySteps(std::move(steps), Group::None);
}

void EditModel::startNewLine(bool above)
{
    const IndentOf current = [this](std::size_t line) { return indentationOf(line); };
    std::vector<Step> steps;
    std::size_t lastLine = std::size_t(-1);
    for (const Selection& s : selections_) {
        const std::size_t line = buffer_.lineOf(s.caret);
        if (line == lastLine)
            continue;
        lastLine = line;
        const std::string text = buffer_.lineText(line);
        std::string indent = leadingBlanks(text);
        if (above) {
            const std::size_t start = buffer_.lineStart(line);
            if (auto smart = smartIndent ? smartIndent(start, std::string::npos, current) : std::nullopt)
                indent = *smart;
            const std::ptrdiff_t n = std::ptrdiff_t(indent.size());
            steps.push_back({{start, start, indent + newline}, n, n});
        } else {
            const std::size_t end = buffer_.lineEnd(line);
            const std::size_t lastSolid = text.find_last_not_of(" \t");
            if (auto smart = smartIndent ? smartIndent(end, std::string::npos, current) : std::nullopt)
                indent = *smart;
            else if (lastSolid != std::string::npos && closerOf(text[lastSolid]) && language.quotes.find(text[lastSolid]) == std::string::npos)
                indent += indentUnit();
            const std::string insert = newline + indent;
            const std::ptrdiff_t n = std::ptrdiff_t(insert.size());
            steps.push_back({{end, end, insert}, n, n});
        }
    }
    applySteps(std::move(steps), Group::None);
}

void EditModel::backspace(bool word)
{
    std::vector<Step> steps;
    for (const Selection& s : selections_) {
        if (!s.empty()) {
            steps.push_back({{s.from(), s.to(), {}}, 0, 0});
            continue;
        }
        const std::size_t c = s.caret;
        if (c == 0) {
            steps.push_back({{0, 0, {}}, 0, 0});
            continue;
        }
        std::size_t from;
        std::size_t to = c;
        if (word) {
            from = stepWord(c, -1);
        } else {
            const char previous = buffer_.at(c - 1);
            const char close = closerOf(previous);
            const std::size_t start = buffer_.lineStart(buffer_.lineOf(c));
            const std::string before = buffer_.text(start, c - start);
            if (autoClose && close && buffer_.at(c) == close) {
                from = c - 1;
                to = c + 1; // (|) loses both
            } else if (insertSpaces && !before.empty() && before.find_first_not_of(' ') == std::string::npos) {
                // In the indentation: back to the previous tab stop
                const std::size_t column = before.size();
                from = start + ((column - 1) / std::size_t(tabSize)) * std::size_t(tabSize);
            } else {
                from = stepCodepoint(c, -1);
            }
        }
        steps.push_back({{from, to, {}}, 0, 0});
    }
    applySteps(std::move(steps), Group::Deleting);
}

void EditModel::deleteForward(bool word)
{
    std::vector<Step> steps;
    for (const Selection& s : selections_) {
        if (!s.empty()) {
            steps.push_back({{s.from(), s.to(), {}}, 0, 0});
            continue;
        }
        const std::size_t to = word ? stepWord(s.caret, 1) : stepCodepoint(s.caret, 1);
        steps.push_back({{s.caret, to, {}}, 0, 0});
    }
    applySteps(std::move(steps), Group::Deleting);
}

bool EditModel::autoIndentLines(bool wholeText)
{
    if (readOnly || !smartIndent)
        return false;
    // The lines holding a selection (a selection ending at a line's start leaves that line out)
    std::vector<std::size_t> lines;
    if (wholeText)
        for (std::size_t l = 0; l < buffer_.lineCount(); ++l)
            lines.push_back(l);
    for (const Selection& sel : wholeText ? std::vector<Selection>() : selections_) {
        const std::size_t first = buffer_.lineOf(sel.from());
        std::size_t last = buffer_.lineOf(sel.to());
        if (last > first && sel.to() == buffer_.lineStart(last))
            --last;
        for (std::size_t l = first; l <= last; ++l)
            lines.push_back(l);
    }
    std::sort(lines.begin(), lines.end());
    lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
    // Each line from the tree as it is, seeing the lines above as already re-indented
    std::map<std::size_t, std::string> changed;
    const IndentOf indentOf = [&](std::size_t line) {
        const auto it = changed.find(line);
        return it != changed.end() ? it->second : indentationOf(line);
    };
    std::vector<TextEdit> edits;
    bool any = false;
    for (std::size_t line : lines) {
        const std::size_t start = buffer_.lineStart(line);
        const std::string old = indentationOf(line);
        const std::size_t content = start + old.size();
        const bool blank = content >= buffer_.lineEnd(line) || buffer_.at(content) == '\r';
        if (blank)
            continue; // empty lines stay empty
        const std::optional<std::string> want = smartIndent(start, content, indentOf);
        if (!want)
            continue;
        any = true;
        changed[line] = *want;
        if (*want != old)
            edits.push_back({start, content, *want});
    }
    if (!edits.empty()) {
        breakUndoGroup();
        // Carets keep their place in the text
        std::vector<Selection> after;
        for (const Selection& sel : selections_)
            after.push_back({mapOffset(sel.anchor, edits, true), mapOffset(sel.caret, edits, true)});
        apply(std::move(edits), std::move(after));
        breakUndoGroup();
    }
    return any;
}

void EditModel::tab()
{
    if (hasSelection()) {
        // Indents every selected line that has something on it
        std::vector<TextEdit> edits;
        for (const auto& [first, last] : selectedLineRuns())
            for (std::size_t line = first; line <= last; ++line)
                if (!buffer_.lineText(line).empty())
                    edits.push_back({buffer_.lineStart(line), buffer_.lineStart(line), indentUnit()});
        apply(std::move(edits));
        return;
    }
    std::vector<Step> steps;
    for (const Selection& s : selections_) {
        const std::string text =
            insertSpaces ? std::string(std::size_t(tabSize) - columnOf(s.caret) % std::size_t(tabSize), ' ') : "\t";
        const std::ptrdiff_t n = std::ptrdiff_t(text.size());
        steps.push_back({{s.caret, s.caret, text}, n, n});
    }
    applySteps(std::move(steps), Group::Typing);
}

void EditModel::unindent()
{
    std::vector<TextEdit> edits;
    for (const auto& [first, last] : selectedLineRuns()) {
        for (std::size_t line = first; line <= last; ++line) {
            const std::string text = buffer_.lineText(line);
            std::size_t n = 0;
            if (!text.empty() && text[0] == '\t')
                n = 1;
            else
                while (n < text.size() && n < std::size_t(tabSize) && text[n] == ' ')
                    ++n;
            if (n)
                edits.push_back({buffer_.lineStart(line), buffer_.lineStart(line) + n, {}});
        }
    }
    apply(std::move(edits));
}

// --- Caret moves ---

void EditModel::moveHorizontally(int direction, bool word, bool extend)
{
    std::vector<Selection> moved;
    for (const Selection& s : selections_) {
        if (!extend && !s.empty() && !word) {
            moved.push_back(Selection::at(direction < 0 ? s.from() : s.to()));
            continue;
        }
        const std::size_t at = word ? stepWord(s.caret, direction) : stepCodepoint(s.caret, direction);
        moved.push_back(Selection::range(extend ? s.anchor : at, at));
    }
    setSelections(std::move(moved), primary_);
}

void EditModel::moveVertically(int lines, bool extend)
{
    std::vector<Selection> moved;
    const long long count = (long long)buffer_.lineCount();
    for (const Selection& s : selections_) {
        const float column = s.column >= 0 ? s.column : float(columnOf(s.caret));
        const long long line = (long long)buffer_.lineOf(s.caret) + lines;
        std::size_t at;
        if (line < 0)
            at = 0;
        else if (line >= count)
            at = buffer_.length();
        else
            at = offsetAtColumn(std::size_t(line), column);
        Selection next = Selection::range(extend ? s.anchor : at, at);
        next.column = column;
        moved.push_back(next);
    }
    setSelections(std::move(moved), primary_);
}

void EditModel::moveToLineEdge(bool end, bool extend)
{
    std::vector<Selection> moved;
    for (const Selection& s : selections_) {
        const std::size_t line = buffer_.lineOf(s.caret);
        std::size_t at;
        if (end) {
            at = buffer_.lineEnd(line);
        } else {
            // Smart home: to the first non-blank, then to the line start
            const std::size_t start = buffer_.lineStart(line);
            const std::size_t indent = start + indentationOf(line).size();
            at = s.caret == indent ? start : indent;
        }
        moved.push_back(Selection::range(extend ? s.anchor : at, at));
    }
    setSelections(std::move(moved), primary_);
}

void EditModel::moveToDocumentEdge(bool end, bool extend)
{
    const std::size_t at = end ? buffer_.length() : 0;
    setSelections({Selection::range(extend ? primary().anchor : at, at)});
}

void EditModel::collapse()
{
    if (selections_.size() > 1)
        setSelections({primary()});
    else if (!primary().empty())
        setSelections({Selection::at(primary().caret)});
}

// --- Selection commands ---

void EditModel::selectAll() { setSelections({Selection::range(0, buffer_.length())}); }

std::pair<std::size_t, std::size_t> EditModel::wordAt(std::size_t offset) const
{
    const std::size_t length = buffer_.length();
    offset = std::min(offset, length);
    // Prefer the word the caret touches on either side
    char c = buffer_.at(offset);
    if ((offset == length || !isWordChar(c)) && offset > 0 && isWordChar(buffer_.at(offset - 1)))
        c = buffer_.at(--offset);
    const int kind = charClass(c);
    if (kind == 2)
        return {offset, offset};
    std::size_t from = offset, to = offset;
    while (from > 0 && charClass(buffer_.at(from - 1)) == kind)
        --from;
    while (to < length && charClass(buffer_.at(to)) == kind)
        ++to;
    return {from, to};
}

void EditModel::selectWordAt(std::size_t offset, bool add)
{
    const auto [from, to] = wordAt(offset);
    if (add)
        addSelection(Selection::range(from, to));
    else
        setSelections({Selection::range(from, to)});
}

void EditModel::selectLines(std::size_t fromLine, std::size_t toLine)
{
    const std::size_t lines = buffer_.lineCount();
    fromLine = std::min(fromLine, lines - 1);
    toLine = std::min(toLine, lines - 1);
    if (toLine < fromLine) {
        // Selecting upwards: the caret goes to the top
        const std::size_t end = fromLine + 1 < lines ? buffer_.lineStart(fromLine + 1) : buffer_.length();
        setSelections({Selection::range(end, buffer_.lineStart(toLine))});
        return;
    }
    const std::size_t end = toLine + 1 < lines ? buffer_.lineStart(toLine + 1) : buffer_.length();
    setSelections({Selection::range(buffer_.lineStart(fromLine), end)});
}

void EditModel::addCaretVertically(int direction)
{
    const Selection& edge = direction < 0 ? selections_.front() : selections_.back();
    const std::size_t line = buffer_.lineOf(edge.caret);
    if ((direction < 0 && line == 0) || (direction > 0 && line + 1 >= buffer_.lineCount()))
        return;
    const float column = edge.column >= 0 ? edge.column : float(columnOf(edge.caret));
    Selection added = Selection::at(offsetAtColumn(direction < 0 ? line - 1 : line + 1, column));
    added.column = column;
    // The others keep their columns too
    std::vector<Selection> all = selections_;
    for (Selection& s : all)
        if (s.column < 0)
            s.column = float(columnOf(s.caret));
    all.push_back(added);
    setSelections(std::move(all), all.size() - 1);
}

bool EditModel::selectNextOccurrence()
{
    const Selection p = primary();
    if (p.empty()) {
        const auto [from, to] = wordAt(p.caret);
        if (from == to)
            return false;
        std::vector<Selection> all = selections_;
        all[primary_] = Selection::range(from, to);
        setSelections(std::move(all), primary_);
        return true;
    }
    const std::string needle = buffer_.text(p.from(), p.to() - p.from());
    const std::string text = buffer_.text();
    auto taken = [&](std::size_t at) {
        return std::any_of(selections_.begin(), selections_.end(),
                           [&](const Selection& s) { return s.from() < at + needle.size() && at < s.to(); });
    };
    std::size_t at = text.find(needle, p.to());
    while (at != std::string::npos && taken(at))
        at = text.find(needle, at + 1);
    if (at == std::string::npos) {
        at = text.find(needle);
        while (at != std::string::npos && taken(at))
            at = text.find(needle, at + 1);
    }
    if (at == std::string::npos)
        return false;
    addSelection(Selection::range(at, at + needle.size()));
    return true;
}

void EditModel::unselectOccurrence()
{
    if (selections_.size() < 2)
        return;
    std::vector<Selection> all = selections_;
    all.erase(all.begin() + std::ptrdiff_t(primary_));
    setSelections(std::move(all), primary_ == 0 ? all.size() - 1 : primary_ - 1);
}

void EditModel::selectAllOccurrences()
{
    Selection p = primary();
    if (p.empty()) {
        const auto [from, to] = wordAt(p.caret);
        if (from == to)
            return;
        p = Selection::range(from, to);
    }
    const std::string needle = buffer_.text(p.from(), p.to() - p.from());
    const std::string text = buffer_.text();
    std::vector<Selection> all;
    std::size_t primary = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        if (at == p.from())
            primary = all.size();
        all.push_back(Selection::range(at, at + needle.size()));
    }
    setSelections(std::move(all), primary);
}

void EditModel::extendSelection()
{
    std::vector<Selection> grown;
    const std::size_t length = buffer_.length();
    for (const Selection& s : selections_) {
        const std::size_t from = s.from(), to = s.to();
        std::vector<std::pair<std::size_t, std::size_t>> candidates;
        const auto word = wordAt(s.empty() ? s.caret : from);
        if (word.first < word.second)
            candidates.push_back(word);
        // Inside quotes on this line
        const std::size_t line = buffer_.lineOf(from);
        if (line == buffer_.lineOf(to)) {
            const std::size_t start = buffer_.lineStart(line);
            const std::string text = buffer_.lineText(line);
            for (char q : language.quotes) {
                const std::size_t open = from > start ? text.rfind(q, from - start - 1) : std::string::npos;
                if (open == std::string::npos)
                    continue;
                const std::size_t close = text.find(q, std::max(open + 1, to - start));
                if (close == std::string::npos)
                    continue;
                candidates.push_back({start + open + 1, start + close});
                candidates.push_back({start + open, start + close + 1});
            }
        }
        // Inside the brackets around it, then with them
        {
            std::string stack;
            std::size_t at = from;
            std::size_t scanned = 0;
            std::size_t open = std::string::npos;
            while (at > 0 && scanned++ < bracketScanLimit) {
                const char c = buffer_.at(--at);
                if (isCloser(c)) {
                    stack.push_back(c);
                } else if (closerOf(c) && language.quotes.find(c) == std::string::npos) {
                    if (stack.empty()) {
                        open = at;
                        break;
                    }
                    if (stack.back() == closerOf(c))
                        stack.pop_back();
                }
            }
            if (open != std::string::npos)
                if (const auto pair = bracketPair(open); pair && pair->second >= to) {
                    candidates.push_back({open + 1, pair->second});
                    candidates.push_back({open, pair->second + 1});
                }
        }
        // Whole lines, without and with the last line break, then everything
        const std::size_t firstLine = buffer_.lineOf(from), lastLine = buffer_.lineOf(to);
        candidates.push_back({buffer_.lineStart(firstLine) + indentationOf(firstLine).size(), buffer_.lineEnd(lastLine)});
        candidates.push_back({buffer_.lineStart(firstLine), lastLine + 1 < buffer_.lineCount() ? buffer_.lineStart(lastLine + 1) : length});
        candidates.push_back({0, length});

        std::pair<std::size_t, std::size_t> best{0, length};
        for (const auto& c : candidates) {
            const bool contains = c.first <= from && c.second >= to && (c.second - c.first) > (to - from);
            if (contains && c.second - c.first < best.second - best.first)
                best = c;
        }
        grown.push_back(Selection::range(best.first, best.second));
    }
    extendHistory_.push_back(selections_);
    keepExtendHistory_ = true;
    setSelections(std::move(grown), primary_);
    keepExtendHistory_ = false;
}

void EditModel::shrinkSelection()
{
    if (extendHistory_.empty())
        return;
    std::vector<Selection> previous = std::move(extendHistory_.back());
    extendHistory_.pop_back();
    keepExtendHistory_ = true;
    setSelections(std::move(previous), primary_);
    keepExtendHistory_ = false;
}

// --- Line commands ---

void EditModel::duplicate()
{
    std::vector<Step> steps;
    std::size_t lastLine = std::size_t(-1);
    for (const Selection& s : selections_) {
        if (!s.empty()) {
            const std::string text = buffer_.text(s.from(), s.to() - s.from());
            const std::ptrdiff_t n = std::ptrdiff_t(text.size());
            steps.push_back({{s.to(), s.to(), text}, s.caret >= s.anchor ? 0 : n, s.caret >= s.anchor ? n : 0});
            continue;
        }
        const std::size_t line = buffer_.lineOf(s.caret);
        const std::size_t start = buffer_.lineStart(line), end = buffer_.lineEnd(line);
        if (line == lastLine) {
            continue;
        }
        lastLine = line;
        const std::string insert = newline + buffer_.text(start, end - start);
        const std::ptrdiff_t caret = std::ptrdiff_t(newline.size() + (s.caret - start));
        steps.push_back({{end, end, insert}, caret, caret});
    }
    applySteps(std::move(steps), Group::None);
}

void EditModel::deleteLines()
{
    std::vector<Step> steps;
    const std::size_t lines = buffer_.lineCount();
    for (const auto& [first, last] : selectedLineRuns()) {
        // The caret keeps its column on the line that moves up into its place
        std::size_t caret = buffer_.lineStart(first);
        for (const Selection& s : selections_)
            if (buffer_.lineOf(s.caret) >= first && buffer_.lineOf(s.caret) <= last) {
                caret = s.caret;
                break;
            }
        const float column = float(columnOf(caret));
        if (last + 1 < lines) {
            const std::size_t from = buffer_.lineStart(first), to = buffer_.lineStart(last + 1);
            const std::ptrdiff_t at = std::ptrdiff_t(offsetAtColumn(last + 1, column) - to);
            steps.push_back({{from, to, {}}, at, at});
        } else if (first > 0) {
            // The last line: take the line break before it, and land on the line above
            const std::size_t from = buffer_.lineEnd(first - 1), to = buffer_.length();
            const std::ptrdiff_t at = std::ptrdiff_t(offsetAtColumn(first - 1, column)) - std::ptrdiff_t(from);
            steps.push_back({{from, to, {}}, at, at});
        } else {
            steps.push_back({{0, buffer_.length(), {}}, 0, 0});
        }
    }
    applySteps(std::move(steps), Group::None);
}

void EditModel::moveLines(int direction)
{
    const auto runs = selectedLineRuns();
    const std::size_t lines = buffer_.lineCount();
    if (runs.empty() || (direction < 0 && runs.front().first == 0) || (direction > 0 && runs.back().second + 1 >= lines))
        return;
    std::vector<TextEdit> edits;
    std::vector<std::ptrdiff_t> deltas; // per run
    for (const auto& [a, b] : runs) {
        const std::size_t blockStart = buffer_.lineStart(a);
        const std::string block = buffer_.text(blockStart, buffer_.lineEnd(b) - blockStart);
        if (direction < 0) {
            const std::size_t previousStart = buffer_.lineStart(a - 1), previousEnd = buffer_.lineEnd(a - 1);
            const std::string previous = buffer_.text(previousStart, previousEnd - previousStart);
            const std::string between = buffer_.text(previousEnd, blockStart - previousEnd);
            const std::size_t end = buffer_.lineEnd(b);
            edits.push_back({previousStart, end, block + between + previous});
            deltas.push_back(-std::ptrdiff_t(previous.size() + between.size()));
        } else {
            const std::size_t nextStart = buffer_.lineStart(b + 1), nextEnd = buffer_.lineEnd(b + 1);
            const std::string next = buffer_.text(nextStart, nextEnd - nextStart);
            const std::string between = buffer_.text(buffer_.lineEnd(b), nextStart - buffer_.lineEnd(b));
            edits.push_back({blockStart, nextEnd, next + between + block});
            deltas.push_back(std::ptrdiff_t(next.size() + between.size()));
        }
    }
    // The text's length doesn't change, so each selection just moves with its lines
    std::vector<Selection> after;
    for (const Selection& s : selections_) {
        const std::size_t line = buffer_.lineOf(s.caret);
        std::ptrdiff_t delta = 0;
        for (std::size_t i = 0; i < runs.size(); ++i)
            if (line >= runs[i].first && line <= runs[i].second + 1 &&
                (line <= runs[i].second || s.caret == buffer_.lineStart(line)))
                delta = deltas[i];
        Selection moved = Selection::range(std::size_t(std::ptrdiff_t(s.anchor) + delta), std::size_t(std::ptrdiff_t(s.caret) + delta));
        after.push_back(moved);
    }
    apply(std::move(edits), std::move(after));
}

void EditModel::joinLines()
{
    std::vector<TextEdit> edits;
    std::vector<std::size_t> joinPoints;
    const std::size_t lines = buffer_.lineCount();
    for (const auto& [first, rawLast] : selectedLineRuns()) {
        const std::size_t last = std::max(rawLast, first + 1);
        for (std::size_t line = first; line < last && line + 1 < lines; ++line) {
            // Trailing blanks of this line, the break, and the next line's indentation become one space
            std::size_t from = buffer_.lineEnd(line);
            const std::size_t start = buffer_.lineStart(line);
            while (from > start && isBlank(buffer_.at(from - 1)))
                --from;
            const std::size_t to = buffer_.lineStart(line + 1) + indentationOf(line + 1).size();
            const bool emptyEither = from == start || to == buffer_.lineEnd(line + 1);
            edits.push_back({from, to, emptyEither ? "" : " "});
        }
    }
    if (edits.empty())
        return;
    std::vector<Selection> after;
    if (!hasSelection()) {
        // Carets go to where their lines were joined
        std::vector<TextEdit> sorted = edits;
        std::sort(sorted.begin(), sorted.end(), [](const TextEdit& a, const TextEdit& b) { return a.from < b.from; });
        for (const Selection& s : selections_) {
            const std::size_t line = buffer_.lineOf(s.caret);
            for (const TextEdit& e : sorted)
                if (buffer_.lineOf(e.from) == line) {
                    after.push_back(Selection::at(mapOffset(e.from, sorted, false)));
                    break;
                }
        }
        if (after.size() != selections_.size())
            after.clear();
    }
    apply(std::move(edits), std::move(after));
}

void EditModel::toggleLineComment()
{
    const std::string& token = language.lineComment;
    if (token.empty()) {
        toggleBlockComment();
        return;
    }
    const bool single = selections_.size() == 1 && primary().empty();
    std::vector<TextEdit> edits;
    for (const auto& [first, last] : selectedLineRuns()) {
        bool allCommented = true, anySolid = false;
        std::size_t minIndent = std::size_t(-1);
        for (std::size_t line = first; line <= last; ++line) {
            const std::string text = buffer_.lineText(line);
            const std::size_t solid = text.find_first_not_of(" \t");
            if (solid == std::string::npos)
                continue;
            anySolid = true;
            minIndent = std::min(minIndent, solid);
            if (text.compare(solid, token.size(), token) != 0)
                allCommented = false;
        }
        for (std::size_t line = first; line <= last; ++line) {
            const std::string text = buffer_.lineText(line);
            const std::size_t solid = text.find_first_not_of(" \t");
            const std::size_t start = buffer_.lineStart(line);
            if (solid == std::string::npos) {
                if (!anySolid) // only blank lines: comment them anyway
                    edits.push_back({start + text.size(), start + text.size(), token + " "});
                continue;
            }
            if (anySolid && allCommented) {
                std::size_t end = solid + token.size();
                if (end < text.size() && text[end] == ' ')
                    ++end;
                edits.push_back({start + solid, start + end, {}});
            } else {
                edits.push_back({start + minIndent, start + minIndent, token + " "});
            }
        }
    }
    if (single) {
        // Like IntelliJ: commenting one line moves on to the next
        const std::size_t line = buffer_.lineOf(primary().caret);
        const float column = float(columnOf(primary().caret));
        apply(std::move(edits));
        if (line + 1 < buffer_.lineCount())
            setSelections({Selection::at(offsetAtColumn(line + 1, column))});
        return;
    }
    apply(std::move(edits));
}

void EditModel::toggleBlockComment()
{
    const std::string& open = language.blockCommentStart;
    const std::string& close = language.blockCommentEnd;
    if (open.empty())
        return;
    std::vector<TextEdit> edits;
    std::vector<Step> steps;
    bool anyEmpty = false;
    for (const Selection& s : selections_)
        anyEmpty = anyEmpty || s.empty();
    if (anyEmpty) {
        for (const Selection& s : selections_) {
            const std::ptrdiff_t n = std::ptrdiff_t(open.size());
            if (s.empty())
                steps.push_back({{s.caret, s.caret, open + close}, n, n});
            else
                steps.push_back({{s.from(), s.to(), open + buffer_.text(s.from(), s.to() - s.from()) + close},
                                 0, std::ptrdiff_t(open.size() + close.size() + (s.to() - s.from()))});
        }
        applySteps(std::move(steps), Group::None);
        return;
    }
    for (const Selection& s : selections_) {
        const std::string text = buffer_.text(s.from(), s.to() - s.from());
        if (text.size() >= open.size() + close.size() && text.compare(0, open.size(), open) == 0 &&
            text.compare(text.size() - close.size(), close.size(), close) == 0) {
            edits.push_back({s.from(), s.from() + open.size(), {}});
            edits.push_back({s.to() - close.size(), s.to(), {}});
        } else {
            edits.push_back({s.from(), s.from(), open});
            edits.push_back({s.to(), s.to(), close});
        }
    }
    apply(std::move(edits));
}

void EditModel::toggleCase()
{
    std::vector<TextEdit> edits;
    for (const Selection& s : selections_) {
        auto [from, to] = s.empty() ? wordAt(s.caret) : std::pair{s.from(), s.to()};
        std::string text = buffer_.text(from, to - from);
        const bool anyLower = std::any_of(text.begin(), text.end(), [](char c) { return c >= 'a' && c <= 'z'; });
        for (char& c : text) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x80)
                c = char(anyLower ? std::toupper(u) : std::tolower(u));
        }
        edits.push_back({from, to, std::move(text)});
    }
    apply(std::move(edits));
}

// --- Clipboard ---

std::string EditModel::copyText(bool& wholeLine) const
{
    if (hasSelection()) {
        wholeLine = false;
        return selectedText();
    }
    wholeLine = true;
    std::string out;
    std::size_t lastLine = std::size_t(-1);
    for (const Selection& s : selections_) {
        const std::size_t line = buffer_.lineOf(s.caret);
        if (line == lastLine)
            continue;
        lastLine = line;
        out += buffer_.lineText(line);
        out += '\n';
    }
    return out;
}

void EditModel::cut()
{
    if (hasSelection()) {
        std::vector<Step> steps;
        for (const Selection& s : selections_)
            steps.push_back({{s.from(), s.to(), {}}, 0, 0});
        applySteps(std::move(steps), Group::None);
    } else {
        deleteLines();
    }
}

// --- Queries ---

std::optional<std::pair<std::size_t, std::size_t>> EditModel::bracketPair(std::size_t offset) const
{
    const auto& brackets = language.brackets;
    auto tryAt = [&](std::size_t at) -> std::optional<std::pair<std::size_t, std::size_t>> {
        const char c = buffer_.at(at);
        const std::size_t i = brackets.find(c);
        if (c == '\0' || i == std::string::npos)
            return std::nullopt;
        const bool opening = i % 2 == 0;
        const char other = opening ? brackets[i + 1] : brackets[i - 1];
        int depth = 0;
        std::size_t scanned = 0;
        if (opening) {
            const std::size_t length = buffer_.length();
            for (std::size_t p = at; p < length && scanned++ < bracketScanLimit;) {
                const std::string_view chunk = buffer_.chunkAt(p).substr(0, bracketScanLimit);
                for (std::size_t k = 0; k < chunk.size(); ++k) {
                    if (chunk[k] == c)
                        ++depth;
                    else if (chunk[k] == other && --depth == 0)
                        return std::pair{at, p + k};
                }
                p += chunk.size();
                scanned += chunk.size();
            }
        } else {
            for (std::size_t p = at + 1; p > 0 && scanned++ < bracketScanLimit;) {
                const char d = buffer_.at(--p);
                if (d == c)
                    ++depth;
                else if (d == other && --depth == 0)
                    return std::pair{p, at};
            }
        }
        return std::nullopt;
    };
    if (auto found = tryAt(offset))
        return found;
    if (offset > 0)
        return tryAt(offset - 1);
    return std::nullopt;
}

} // namespace cm
