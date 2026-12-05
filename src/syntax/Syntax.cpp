#include "Syntax.hpp"

#include "core/TextBuffer.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <memory>
#include <regex>
#include <thread>

namespace cm {

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

/** Row and column (in bytes) of an offset, the way tree-sitter counts them */
TSPoint pointAt(const TextBuffer& buffer, std::size_t offset)
{
    const std::size_t row = buffer.lineOf(offset);
    return {std::uint32_t(row), std::uint32_t(offset - buffer.lineStart(row))};
}

const char* readBuffer(void* payload, std::uint32_t byte, TSPoint, std::uint32_t* bytesRead)
{
    const std::string_view chunk = static_cast<const TextBuffer*>(payload)->chunkAt(byte);
    *bytesRead = std::uint32_t(chunk.size());
    return chunk.data();
}

const char* readSnapshot(void* payload, std::uint32_t byte, TSPoint, std::uint32_t* bytesRead)
{
    const std::string_view chunk = static_cast<const TextSnapshot*>(payload)->chunkAt(byte);
    *bytesRead = std::uint32_t(chunk.size());
    return chunk.data();
}

TSTree* parseBuffer(TSParser* parser, TSTree* old, const TextBuffer& buffer)
{
    TSInput input{const_cast<TextBuffer*>(&buffer), readBuffer, TSInputEncodingUTF8, nullptr};
    return ts_parser_parse(parser, old, input);
}

TSInputEdit toTs(const SyntaxEdit& e)
{
    return {e.startByte, e.oldEndByte, e.newEndByte,
            {e.startRow, e.startColumn}, {e.oldEndRow, e.oldEndColumn}, {e.newEndRow, e.newEndColumn}};
}

/** Longest capture a predicate (#match?, #eq?, #any-of?) looks at */
constexpr std::size_t maxPredicateText = 256;

/** One text predicate from the query (#eq?, #match?, #any-of? and their #not- forms) */
struct Predicate {
    enum class Op { Eq, Match, AnyOf } op;
    bool negate = false;
    std::uint32_t capture = 0;
    // Compare with another capture's text instead of a literal (#eq? @a @b)
    bool otherIsCapture = false;
    std::uint32_t otherCapture = 0;
    std::vector<std::string> values;
    std::shared_ptr<std::regex> regex;
};

/** A compiled query and its text predicates */
struct Query {
    TSQuery* query = nullptr;
    // Per pattern, the predicates to check
    std::vector<std::vector<Predicate>> predicates;

    Query() = default;
    Query(const Query&) = delete;
    Query& operator=(const Query&) = delete;
    ~Query()
    {
        if (query)
            ts_query_delete(query);
    }

    /** Null (and a message) if it doesn't compile */
    static std::unique_ptr<Query> compile(const TSLanguage* language, const std::string& source, const char* what,
                                          const std::string& id)
    {
        std::uint32_t errorOffset = 0;
        TSQueryError error = TSQueryErrorNone;
        TSQuery* query = ts_query_new(language, source.data(), std::uint32_t(source.size()), &errorOffset, &error);
        if (!query) {
            const std::string near = source.substr(std::min<std::size_t>(errorOffset, source.size()), 60);
            std::fprintf(stderr, "syntax: %s %s query error %d at %u: %s\n", id.c_str(), what, int(error), errorOffset,
                         near.c_str());
            return nullptr;
        }
        auto out = std::make_unique<Query>();
        out->query = query;
        out->readPredicates();
        return out;
    }

    std::string captureName(std::uint32_t index) const
    {
        std::uint32_t length = 0;
        const char* name = ts_query_capture_name_for_id(query, index, &length);
        return std::string(name, length);
    }

    void readPredicates()
    {
        const std::uint32_t patterns = ts_query_pattern_count(query);
        predicates.resize(patterns);
        for (std::uint32_t p = 0; p < patterns; ++p) {
            std::uint32_t count = 0;
            const TSQueryPredicateStep* steps = ts_query_predicates_for_pattern(query, p, &count);
            std::vector<const TSQueryPredicateStep*> current;
            for (std::uint32_t i = 0; i < count; ++i) {
                if (steps[i].type != TSQueryPredicateStepTypeDone) {
                    current.push_back(&steps[i]);
                    continue;
                }
                addPredicate(p, current);
                current.clear();
            }
        }
    }

    std::string stringValue(const TSQueryPredicateStep* step) const
    {
        std::uint32_t length = 0;
        const char* text = ts_query_string_value_for_id(query, step->value_id, &length);
        return std::string(text, length);
    }

    void addPredicate(std::uint32_t pattern, const std::vector<const TSQueryPredicateStep*>& steps)
    {
        if (steps.size() < 2 || steps[0]->type != TSQueryPredicateStepTypeString ||
            steps[1]->type != TSQueryPredicateStepTypeCapture)
            return;
        std::string name = stringValue(steps[0]);
        Predicate predicate;
        if (name.rfind("not-", 0) == 0) {
            predicate.negate = true;
            name = name.substr(4);
        }
        if (name == "eq?")
            predicate.op = Predicate::Op::Eq;
        else if (name == "match?" || name == "lua-match?")
            predicate.op = Predicate::Op::Match;
        else if (name == "any-of?")
            predicate.op = Predicate::Op::AnyOf;
        else
            return; // #set!, #is? and the like don't change what matches here
        predicate.capture = steps[1]->value_id;
        for (std::size_t i = 2; i < steps.size(); ++i) {
            if (steps[i]->type == TSQueryPredicateStepTypeCapture) {
                predicate.otherIsCapture = true;
                predicate.otherCapture = steps[i]->value_id;
            } else {
                predicate.values.push_back(stringValue(steps[i]));
            }
        }
        if (predicate.op == Predicate::Op::Match && !predicate.values.empty()) {
            try {
                predicate.regex = std::make_shared<std::regex>(predicate.values[0], std::regex::ECMAScript | std::regex::optimize);
            } catch (const std::regex_error&) {
                return;
            }
        }
        predicates[pattern].push_back(std::move(predicate));
    }

    /** [Text] is a TextBuffer, or a TextSnapshot on the parse thread: anything with text(offset, count) */
    template <typename Text>
    bool matches(const TSQueryMatch& match, const Text& buffer) const
    {
        for (const Predicate& predicate : predicates[match.pattern_index]) {
            // Predicates test names and short tokens. A longer capture counts as no match without being read: that
            // keeps a huge node (a megabyte string in some file) away from std::regex, which recurses per character
            // and would overflow the stack
            bool tooLong = false;
            auto captureText = [&](std::uint32_t id) -> std::string {
                for (std::uint16_t i = 0; i < match.capture_count; ++i)
                    if (match.captures[i].index == id) {
                        const TSNode node = match.captures[i].node;
                        const std::size_t length = ts_node_end_byte(node) - ts_node_start_byte(node);
                        if (length > maxPredicateText) {
                            tooLong = true;
                            return {};
                        }
                        return buffer.text(ts_node_start_byte(node), length);
                    }
                return {};
            };
            const std::string text = captureText(predicate.capture);
            const std::string other = predicate.otherIsCapture ? captureText(predicate.otherCapture) : std::string();
            if (tooLong) {
                if (!predicate.negate)
                    return false;
                continue;
            }
            bool result = false;
            switch (predicate.op) {
            case Predicate::Op::Eq:
                result = predicate.otherIsCapture ? text == other
                                                  : (!predicate.values.empty() && text == predicate.values[0]);
                break;
            case Predicate::Op::Match:
                result = predicate.regex && std::regex_search(text, *predicate.regex);
                break;
            case Predicate::Op::AnyOf:
                result = std::find(predicate.values.begin(), predicate.values.end(), text) != predicate.values.end();
                break;
            }
            if (result == predicate.negate)
                return false;
        }
        return true;
    }
};

/**
 * Compiled queries, shared by every Syntax for the same language and source. Compiling is slow (C++'s highlights take
 * about 25 ms, its outline about 40), and a compiled query is read-only, so tabs and threads can share one. A query that
 * didn't compile is remembered too, as null
 */
std::shared_ptr<const Query> sharedQuery(const TSLanguage* language, const std::string& source, const char* what,
                                         const std::string& id)
{
    static std::mutex mutex;
    static std::map<std::pair<const TSLanguage*, std::string>, std::shared_ptr<const Query>> cache;
    std::lock_guard lock(mutex);
    auto key = std::make_pair(language, source);
    auto it = cache.find(key);
    if (it == cache.end())
        it = cache.emplace(std::move(key), std::shared_ptr<const Query>(Query::compile(language, source, what, id))).first;
    return it->second;
}

/** The fold regions in [tree]: one per first line (the largest), each with a line strictly inside to hide */
template <typename Text>
std::vector<FoldRange> computeFolds(const Query& query, TSTree* tree, const Text& buffer)
{
    std::vector<FoldRange> out;
    TSQueryCursor* cursor = ts_query_cursor_new();
    ts_query_cursor_exec(cursor, query.query, ts_tree_root_node(tree));
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        if (!query.predicates[match.pattern_index].empty() && !query.matches(match, buffer))
            continue;
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
            const TSNode node = match.captures[i].node;
            const std::size_t first = ts_node_start_point(node).row;
            std::size_t last = ts_node_end_point(node).row;
            // A node ending at a line's start (a trailing newline) ends on the line before
            if (ts_node_end_point(node).column == 0 && last > first)
                --last;
            if (last >= first + 2)
                out.push_back({first, last});
        }
    }
    ts_query_cursor_delete(cursor);
    std::sort(out.begin(), out.end(), [](const FoldRange& a, const FoldRange& b) {
        return a.startLine != b.startLine ? a.startLine < b.startLine : a.endLine > b.endLine;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const FoldRange& a, const FoldRange& b) { return a.startLine == b.startLine; }),
              out.end());
    return out;
}

/** The outline items in [tree], in document order, with their depths */
template <typename Text>
std::vector<OutlineItem> computeOutline(const Query& query, TSTree* tree, const Text& buffer)
{
    std::vector<OutlineItem> items;
    // Names are one line, whitespace squeezed, and not too long
    auto text = [&](TSNode node) {
        const std::size_t s = ts_node_start_byte(node), e = ts_node_end_byte(node);
        const std::string raw = buffer.text(s, std::min<std::size_t>(e - s, 200));
        std::string out;
        for (char c : raw) {
            const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r';
            if (space) {
                if (!out.empty() && out.back() != ' ')
                    out += ' ';
            } else {
                out += c;
            }
        }
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        return out;
    };
    TSQueryCursor* cursor = ts_query_cursor_new();
    ts_query_cursor_exec(cursor, query.query, ts_tree_root_node(tree));
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        if (!query.predicates[match.pattern_index].empty() && !query.matches(match, buffer))
            continue;
        OutlineItem item;
        bool haveItem = false, haveName = false;
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
            const TSNode node = match.captures[i].node;
            const std::string name = query.captureName(match.captures[i].index);
            if (name == "item" || name.rfind("item.", 0) == 0) {
                item.kind = name.size() > 5 ? name.substr(5) : "";
                item.start = ts_node_start_byte(node);
                item.end = ts_node_end_byte(node);
                haveItem = true;
            } else if (name == "name") {
                item.name = haveName ? item.name + " " + text(node) : text(node);
                if (!haveName)
                    item.nameStart = ts_node_start_byte(node);
                haveName = true;
            } else if (name == "context") {
                item.context = item.context.empty() ? text(node) : item.context + " " + text(node);
            }
        }
        if (haveItem && haveName && !item.name.empty())
            items.push_back(std::move(item));
    }
    ts_query_cursor_delete(cursor);
    // Document order, an outer item before the ones inside it; the same node matched twice counts once
    std::sort(items.begin(), items.end(), [](const OutlineItem& a, const OutlineItem& b) {
        return a.start != b.start ? a.start < b.start : a.end > b.end;
    });
    items.erase(std::unique(items.begin(), items.end(), [](const OutlineItem& a, const OutlineItem& b) {
                    return a.start == b.start && a.end == b.end && a.nameStart == b.nameStart;
                }),
                items.end());
    // Depth: how many earlier items still hold this one
    std::vector<std::size_t> open; // ends of the items holding the current one
    for (OutlineItem& item : items) {
        while (!open.empty() && open.back() <= item.start)
            open.pop_back();
        item.depth = int(open.size());
        open.push_back(item.end);
    }
    return items;
}

/** Captures that only feed predicates (@_name) or other tools (@spell, @nospell) don't color anything */
constexpr HighlightKind noKind = HighlightKind(0xffff);

} // namespace

struct Syntax::Impl {
    LanguageSpec spec;
    TSParser* parser = nullptr;
    TSTree* tree = nullptr;
    std::shared_ptr<const Query> highlights;
    std::shared_ptr<const Query> foldsQuery;
    // From the last parse; found on the parse thread, as they take a while in a big file
    std::vector<FoldRange> folds;
    // Compiled when first asked for: only the Structure window wants it
    std::shared_ptr<const Query> outline;
    bool outlineCompiled = false;
    // While the Structure window shows this file, the parse thread finds its outline too
    std::atomic<bool> wantOutline{false};
    std::vector<OutlineItem> outlineItems;
    // Compiled when first asked for, on the first Enter
    std::shared_ptr<const Query> indents;
    bool indentsCompiled = false;
    // Per capture of [indents], what it means (IndentFlag bits)
    std::vector<unsigned> indentFlags;
    bool outlineFound = false; // by the last job
    std::vector<std::string> kinds;
    // Per capture, its HighlightKind (or noKind)
    std::vector<HighlightKind> captureKinds;
    double lastParseMs = 0;

    // Background parsing: one job at a time on [worker]. Edits made while it runs are applied to its result, then
    // the next job starts from the text as it is then
    const TextBuffer* buffer = nullptr;
    Syntax::Poster post;
    std::function<void()> updated;
    std::thread worker;
    bool jobRunning = false;
    bool dirty = false;
    std::vector<SyntaxEdit> editsSinceJob;
    std::atomic<bool> cancel{false};
    // Posted results check this before touching the Impl
    std::shared_ptr<char> alive = std::make_shared<char>(0);

    void startJob();
    void finishJob(TSTree* tree, double ms, std::vector<FoldRange> folds, std::optional<std::vector<OutlineItem>> items);

    ~Impl()
    {
        cancel = true;
        if (worker.joinable())
            worker.join();
        if (tree)
            ts_tree_delete(tree);
        if (parser)
            ts_parser_delete(parser);
    }
};

void Syntax::Impl::startJob()
{
    if (worker.joinable())
        worker.join(); // the last job is done: its result was installed, which is what let this one start
    jobRunning = true;
    dirty = false;
    editsSinceJob.clear();
    TSTree* old = tree ? ts_tree_copy(tree) : nullptr;
    worker = std::thread([this, snapshot = buffer->snapshot(), old, language = spec.language, foldsQuery = foldsQuery,
                          outlineQuery = wantOutline ? outline : nullptr, alive = std::weak_ptr<char>(this->alive), post = this->post] {
        const auto start = Clock::now();
        TSParser* parser = ts_parser_new();
        ts_parser_set_language(parser, language);
        TSInput input{const_cast<TextSnapshot*>(&snapshot), readSnapshot, TSInputEncodingUTF8, nullptr};
        TSParseOptions options{const_cast<std::atomic<bool>*>(&cancel), [](TSParseState* state) {
                                   return static_cast<std::atomic<bool>*>(state->payload)->load();
                               }};
        TSTree* result = ts_parser_parse_with_options(parser, old, input, options);
        ts_parser_delete(parser);
        if (old)
            ts_tree_delete(old);
        const double ms = msSince(start);
        if (!result)
            return; // cancelled: the Syntax is going away
        std::vector<FoldRange> folds;
        if (foldsQuery && !cancel)
            folds = computeFolds(*foldsQuery, result, snapshot);
        std::optional<std::vector<OutlineItem>> items;
        if (outlineQuery && !cancel)
            items = computeOutline(*outlineQuery, result, snapshot);
        post([this, result, ms, alive, folds = std::move(folds), items = std::move(items)]() mutable {
            if (alive.expired()) {
                ts_tree_delete(result);
                return;
            }
            finishJob(result, ms, std::move(folds), std::move(items));
        });
    });
}

void Syntax::Impl::finishJob(TSTree* result, double ms, std::vector<FoldRange> found,
                             std::optional<std::vector<OutlineItem>> items)
{
    // What was found for the text as it was is kept only if it hasn't changed since; otherwise the next job brings it
    outlineFound = false;
    if (editsSinceJob.empty()) {
        folds = std::move(found);
        if (items) {
            outlineItems = std::move(*items);
            outlineFound = true;
        }
    }
    // Bring the new tree up to the edits made while it was parsed
    for (const SyntaxEdit& e : editsSinceJob) {
        const TSInputEdit edit = toTs(e);
        ts_tree_edit(result, &edit);
    }
    editsSinceJob.clear();
    if (tree)
        ts_tree_delete(tree);
    tree = result;
    lastParseMs = ms;
    jobRunning = false;
    if (dirty)
        startJob();
    if (updated)
        updated();
}

SyntaxEdit describeEdit(const TextBuffer& buffer, std::size_t offset, std::size_t removed, std::string_view inserted)
{
    const TSPoint start = pointAt(buffer, offset);
    const TSPoint oldEnd = pointAt(buffer, offset + removed);
    TSPoint newEnd = start;
    for (char c : inserted) {
        if (c == '\n') {
            ++newEnd.row;
            newEnd.column = 0;
        } else {
            ++newEnd.column;
        }
    }
    return {std::uint32_t(offset), std::uint32_t(offset + removed), std::uint32_t(offset + inserted.size()),
            start.row, start.column, oldEnd.row, oldEnd.column, newEnd.row, newEnd.column};
}

std::unique_ptr<Syntax> Syntax::create(const LanguageSpec& spec)
{
    auto impl = std::make_unique<Impl>();
    impl->spec = spec;
    impl->parser = ts_parser_new();
    if (!ts_parser_set_language(impl->parser, spec.language)) {
        std::fprintf(stderr, "syntax: grammar %s has an ABI this tree-sitter can't load\n", spec.id.c_str());
        return nullptr;
    }
    impl->highlights = sharedQuery(spec.language, spec.highlightsQuery, "highlights", spec.id);
    if (!impl->highlights)
        return nullptr;
    // The optional queries: a broken one is left out, and the rest still work
    if (!spec.foldsQuery.empty())
        impl->foldsQuery = sharedQuery(spec.language, spec.foldsQuery, "folds", spec.id);

    std::map<std::string, HighlightKind> byName;
    const std::uint32_t captures = ts_query_capture_count(impl->highlights->query);
    for (std::uint32_t i = 0; i < captures; ++i) {
        const std::string key = impl->highlights->captureName(i);
        if (key.empty() || key[0] == '_' || key == "spell" || key == "nospell") {
            impl->captureKinds.push_back(noKind);
            continue;
        }
        auto [it, added] = byName.try_emplace(key, HighlightKind(impl->kinds.size()));
        if (added)
            impl->kinds.push_back(key);
        impl->captureKinds.push_back(it->second);
    }
    return std::unique_ptr<Syntax>(new Syntax(std::move(impl)));
}

Syntax::Syntax(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Syntax::~Syntax() = default;

bool Syntax::hasTree() const { return impl_->tree != nullptr; }

bool Syntax::parsing() const { return impl_->jobRunning || impl_->dirty; }

double Syntax::lastParseMs() const { return impl_->lastParseMs; }

const std::vector<std::string>& Syntax::kinds() const { return impl_->kinds; }

void Syntax::parse(const TextBuffer& buffer)
{
    const auto start = Clock::now();
    TSTree* tree = parseBuffer(impl_->parser, nullptr, buffer);
    if (impl_->tree)
        ts_tree_delete(impl_->tree);
    impl_->tree = tree;
    impl_->folds = impl_->foldsQuery && tree ? computeFolds(*impl_->foldsQuery, tree, buffer) : std::vector<FoldRange>{};
    impl_->lastParseMs = msSince(start);
}

void Syntax::startBackground(const TextBuffer& buffer, Poster post, std::function<void()> updated)
{
    impl_->buffer = &buffer;
    impl_->post = std::move(post);
    impl_->updated = std::move(updated);
    if (impl_->jobRunning)
        impl_->dirty = true;
    else
        impl_->startJob();
}

void Syntax::edit(const SyntaxEdit& edit, const TextBuffer& after)
{
    // Shift the tree now, so highlights stay on their tokens until the reparse arrives
    if (impl_->tree) {
        const TSInputEdit tsEdit = toTs(edit);
        ts_tree_edit(impl_->tree, &tsEdit);
    }
    if (!impl_->buffer) {
        // Not in the background: reparse here and now
        if (impl_->tree) {
            const auto start = Clock::now();
            TSTree* tree = parseBuffer(impl_->parser, impl_->tree, after);
            ts_tree_delete(impl_->tree);
            impl_->tree = tree;
            impl_->lastParseMs = msSince(start);
        }
        return;
    }
    if (impl_->jobRunning) {
        impl_->editsSinceJob.push_back(edit);
        impl_->dirty = true;
    } else {
        impl_->startJob();
    }
}

std::vector<HighlightSpan> Syntax::highlights(const TextBuffer& buffer, std::size_t start, std::size_t end) const
{
    std::vector<HighlightSpan> spans;
    if (!impl_->tree)
        return spans;
    TSQueryCursor* cursor = ts_query_cursor_new();
    ts_query_cursor_set_byte_range(cursor, std::uint32_t(start), std::uint32_t(end));
    const Query& query = *impl_->highlights;
    ts_query_cursor_exec(cursor, query.query, ts_tree_root_node(impl_->tree));

    TSQueryMatch match;
    std::uint32_t captureIndex = 0;
    // A node matched by several patterns takes the last one: the queries list general patterns first
    // ((identifier) @variable) and specific ones after, and C++'s come after C's
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> byNode;
    while (ts_query_cursor_next_capture(cursor, &match, &captureIndex)) {
        const TSQueryCapture& capture = match.captures[captureIndex];
        const std::size_t s = ts_node_start_byte(capture.node);
        const std::size_t e = ts_node_end_byte(capture.node);
        const HighlightKind kind = impl_->captureKinds[capture.index];
        if (kind == noKind)
            continue;
        if (!query.predicates[match.pattern_index].empty() && !query.matches(match, buffer))
            continue;
        auto [it, added] = byNode.try_emplace({s, e}, spans.size());
        if (added)
            spans.push_back({s, e, kind});
        else
            spans[it->second].kind = kind;
    }
    // Outer spans before the ones inside them, so painting in order leaves the innermost on top
    std::stable_sort(spans.begin(), spans.end(), [](const HighlightSpan& a, const HighlightSpan& b) {
        return a.start != b.start ? a.start < b.start : a.end > b.end;
    });
    ts_query_cursor_delete(cursor);
    return spans;
}

bool Syntax::hasFolds() const { return impl_->foldsQuery != nullptr; }

bool Syntax::hasOutline() const
{
    if (!impl_->outlineCompiled) {
        impl_->outlineCompiled = true;
        if (!impl_->spec.outlineQuery.empty())
            impl_->outline = sharedQuery(impl_->spec.language, impl_->spec.outlineQuery, "outline", impl_->spec.id);
    }
    return impl_->outline != nullptr;
}

const std::vector<FoldRange>& Syntax::folds() const { return impl_->folds; }

namespace {

enum IndentFlag : unsigned { Indent = 1, Outdent = 2, Open = 4, Ignore = 8 };

/** Whether the node's last token is one the parser made up (a ";" it expected): the node isn't finished */
bool endsMissing(TSNode node)
{
    for (int depth = 0; depth < 64; ++depth) {
        const std::uint32_t count = ts_node_child_count(node);
        if (count == 0)
            break;
        node = ts_node_child(node, count - 1);
    }
    return ts_node_is_missing(node);
}

bool isBlank(char c) { return c == ' ' || c == '\t'; }
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

} // namespace

bool Syntax::hasIndents() const
{
    if (!impl_->indentsCompiled) {
        impl_->indentsCompiled = true;
        if (!impl_->spec.indentsQuery.empty())
            impl_->indents = sharedQuery(impl_->spec.language, impl_->spec.indentsQuery, "indents", impl_->spec.id);
        if (impl_->indents) {
            const std::uint32_t count = ts_query_capture_count(impl_->indents->query);
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::string name = impl_->indents->captureName(i);
                impl_->indentFlags.push_back(name == "indent"          ? Indent
                                             : name == "outdent"       ? Outdent
                                             : name == "indent.open"   ? Open
                                             : name == "indent.ignore" ? Ignore
                                                                       : 0u);
            }
        }
    }
    return impl_->indents != nullptr;
}

std::optional<std::string> Syntax::indentFor(const TextBuffer& buffer, std::size_t boundary, std::size_t content,
                                             const std::string& unit,
                                             const std::function<std::string(std::size_t line)>& indentOf) const
{
    if (!impl_->tree || parsing() || !hasIndents())
        return std::nullopt;
    const Query& query = *impl_->indents;
    const std::size_t length = buffer.length();
    boundary = std::min(boundary, length);
    const bool hasContent = content != std::string::npos && content < length && !isSpace(buffer.at(content));

    // The token the line is about: its first one, or for an empty line the last one before it
    std::size_t lookup;
    if (hasContent) {
        lookup = content;
    } else {
        std::size_t i = boundary;
        while (i > 0 && isSpace(buffer.at(i - 1)))
            --i;
        if (i == 0)
            return std::string(); // nothing before it: the top level
        lookup = i - 1;
    }
    // Where the text before the line ends: a node ending there may still go on (an "open" one, or an unfinished one)
    const std::size_t solidEnd = hasContent ? boundary : lookup + 1;

    const TSNode root = ts_tree_root_node(impl_->tree);
    const TSNode leaf = ts_node_descendant_for_byte_range(root, std::uint32_t(lookup), std::uint32_t(lookup + 1));
    if (ts_node_is_null(leaf))
        return std::nullopt;

    // What the query says about the nodes around here
    std::map<const void*, unsigned> flags;
    auto collect = [&](std::size_t lo, std::size_t hi) {
        TSQueryCursor* cursor = ts_query_cursor_new();
        ts_query_cursor_set_byte_range(cursor, std::uint32_t(lo), std::uint32_t(std::max(hi, lo + 1)));
        ts_query_cursor_exec(cursor, query.query, root);
        TSQueryMatch match;
        std::uint32_t index = 0;
        while (ts_query_cursor_next_capture(cursor, &match, &index)) {
            if (!query.predicates[match.pattern_index].empty() && !query.matches(match, buffer))
                continue;
            const TSQueryCapture& capture = match.captures[index];
            flags[capture.node.id] |= impl_->indentFlags[capture.index];
        }
        ts_query_cursor_delete(cursor);
    };
    collect(std::min(lookup, boundary > 0 ? boundary - 1 : 0), std::max(lookup, boundary) + 1);
    auto has = [&](TSNode node, unsigned flag) {
        const auto it = flags.find(node.id);
        return it != flags.end() && (it->second & flag) != 0;
    };

    // Up from the token: nodes starting on the line itself, then the first one before it that holds the line
    bool outdent = false;
    TSNode holder = {};
    bool found = false;
    for (TSNode n = leaf; !ts_node_is_null(n); n = ts_node_parent(n)) {
        if (ts_node_is_error(n))
            return std::nullopt; // broken code: the caller's simple rule does better
        const std::size_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
        if (s < boundary && e > boundary && has(n, Ignore))
            return std::nullopt; // inside a comment or a string
        if (s >= boundary) {
            if (hasContent && s == content && has(n, Outdent))
                outdent = true;
            continue;
        }
        if (e > boundary || (e >= solidEnd && (has(n, Open) || endsMissing(n)))) {
            holder = n;
            found = true;
            break;
        }
    }
    if (!found)
        holder = root;
    const bool top = ts_node_eq(holder, root);
    const std::size_t holderRow = ts_node_start_point(holder).row;
    const std::string base = top ? std::string() : indentOf(holderRow);
    if (outdent)
        return base;

    // A sibling before the line, first on its own line: line up with it
    TSNode child = ts_node_first_child_for_byte(holder, std::uint32_t(boundary));
    TSNode sibling = ts_node_is_null(child)
                         ? (ts_node_named_child_count(holder) ? ts_node_named_child(holder, ts_node_named_child_count(holder) - 1) : TSNode{})
                         : ts_node_prev_named_sibling(child);
    for (int tries = 0; !ts_node_is_null(sibling) && tries < 64; ++tries, sibling = ts_node_prev_named_sibling(sibling)) {
        const std::size_t row = ts_node_start_point(sibling).row;
        if (!top && row <= holderRow)
            break;
        if (ts_node_end_byte(sibling) > boundary || ts_node_is_error(sibling))
            continue;
        collect(ts_node_start_byte(sibling), ts_node_start_byte(sibling) + 1);
        if (has(sibling, Outdent) || has(sibling, Ignore))
            continue;
        const std::size_t lineStart = buffer.lineStart(row);
        bool first = true;
        for (std::size_t i = lineStart; i < ts_node_start_byte(sibling) && first; ++i)
            first = isBlank(buffer.at(i));
        if (first)
            return indentOf(row);
    }

    // One level in if a node starting on the holder's line says so; several there count once
    bool indent = false;
    for (TSNode n = holder; !top && !ts_node_is_null(n) && ts_node_start_point(n).row == holderRow; n = ts_node_parent(n))
        indent = indent || has(n, Indent);
    return indent ? base + unit : base;
}

std::vector<OutlineItem> Syntax::outline(const TextBuffer& buffer) const
{
    if (!impl_->tree || !hasOutline())
        return {};
    return computeOutline(*impl_->outline, impl_->tree, buffer);
}

const std::vector<OutlineItem>& Syntax::lastOutline() const { return impl_->outlineItems; }

bool Syntax::outlineFound() const { return impl_->outlineFound; }

void Syntax::setWantOutline(bool want)
{
    impl_->wantOutline = want && hasOutline();
}

} // namespace cm
