#include "Syntax.hpp"

#include "core/TextBuffer.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <regex>
#include <thread>

extern "C" const TSLanguage* tree_sitter_cpp();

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

} // namespace

struct Syntax::Impl {
    LanguageSpec spec;
    TSParser* parser = nullptr;
    TSTree* tree = nullptr;
    TSQuery* query = nullptr;
    std::vector<std::string> kinds;
    // Per capture, its HighlightKind
    std::vector<HighlightKind> captureKinds;
    // Per pattern, the predicates to check
    std::vector<std::vector<Predicate>> predicates;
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
    void finishJob(TSTree* tree, double ms);

    ~Impl()
    {
        cancel = true;
        if (worker.joinable())
            worker.join();
        if (tree)
            ts_tree_delete(tree);
        if (query)
            ts_query_delete(query);
        if (parser)
            ts_parser_delete(parser);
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
            return; // #set!, #is? and the like don't change what's highlighted here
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

    bool matches(const TSQueryMatch& match, const TextBuffer& buffer) const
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

void Syntax::Impl::startJob()
{
    if (worker.joinable())
        worker.join(); // the last job is done: its result was installed, which is what let this one start
    jobRunning = true;
    dirty = false;
    editsSinceJob.clear();
    TSTree* old = tree ? ts_tree_copy(tree) : nullptr;
    worker = std::thread([this, snapshot = buffer->snapshot(), old, language = spec.language,
                          alive = std::weak_ptr<char>(this->alive), post = this->post] {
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
        post([this, result, ms, alive] {
            if (alive.expired()) {
                ts_tree_delete(result);
                return;
            }
            finishJob(result, ms);
        });
    });
}

void Syntax::Impl::finishJob(TSTree* result, double ms)
{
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
    std::uint32_t errorOffset = 0;
    TSQueryError error = TSQueryErrorNone;
    impl->query = ts_query_new(spec.language, spec.highlightsQuery.data(), std::uint32_t(spec.highlightsQuery.size()),
                               &errorOffset, &error);
    if (!impl->query) {
        const std::string near = spec.highlightsQuery.substr(errorOffset, 60);
        std::fprintf(stderr, "syntax: %s highlights query error %d at %u: %s\n", spec.id.c_str(), int(error),
                     errorOffset, near.c_str());
        return nullptr;
    }

    std::map<std::string, HighlightKind> byName;
    const std::uint32_t captures = ts_query_capture_count(impl->query);
    for (std::uint32_t i = 0; i < captures; ++i) {
        std::uint32_t length = 0;
        const char* name = ts_query_capture_name_for_id(impl->query, i, &length);
        const std::string key(name, length);
        auto [it, added] = byName.try_emplace(key, HighlightKind(impl->kinds.size()));
        if (added)
            impl->kinds.push_back(key);
        impl->captureKinds.push_back(it->second);
    }
    impl->readPredicates();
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
    ts_query_cursor_exec(cursor, impl_->query, ts_tree_root_node(impl_->tree));

    TSQueryMatch match;
    std::uint32_t captureIndex = 0;
    // A node matched by several patterns takes the last one: the queries list general patterns first
    // ((identifier) @variable) and specific ones after, and C++'s come after C's
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> byNode;
    while (ts_query_cursor_next_capture(cursor, &match, &captureIndex)) {
        const TSQueryCapture& capture = match.captures[captureIndex];
        const std::size_t s = ts_node_start_byte(capture.node);
        const std::size_t e = ts_node_end_byte(capture.node);
        if (!impl_->predicates[match.pattern_index].empty() && !impl_->matches(match, buffer))
            continue;
        const HighlightKind kind = impl_->captureKinds[capture.index];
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

} // namespace cm

// Built from the grammars' queries/highlights.scm by cm_embed_text (cmake/EmbedText.cmake)
extern "C" const char cm_text_cpp_highlights[];

namespace cm {

const LanguageSpec& cppLanguage()
{
    static const LanguageSpec spec{"cpp", tree_sitter_cpp(), cm_text_cpp_highlights};
    return spec;
}

} // namespace cm
