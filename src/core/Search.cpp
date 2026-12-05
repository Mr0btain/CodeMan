#include "Search.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include <pcre2.h>

#include <algorithm>
#include <cctype>

namespace cm {

struct Matcher::Code {
    pcre2_code* code = nullptr;
    ~Code()
    {
        if (code)
            pcre2_code_free(code);
    }
};

namespace {

/** [text] with every character that means something in a pattern escaped */
std::string escapeRegex(std::string_view text)
{
    std::string out;
    for (char c : text) {
        if (std::string_view("\\^$.|?*+()[]{}").find(c) != std::string_view::npos)
            out += '\\';
        out += c;
    }
    return out;
}

/** Runs [code] on [text] from [from]; the match's ovector, or null */
struct MatchData {
    pcre2_match_data* data;
    explicit MatchData(const pcre2_code* code) : data(pcre2_match_data_create_from_pattern(code, nullptr)) {}
    ~MatchData() { pcre2_match_data_free(data); }
};

} // namespace

Matcher::~Matcher() = default;

std::unique_ptr<Matcher> Matcher::compile(const SearchQuery& query, std::string* error)
{
    if (query.pattern.empty()) {
        if (error)
            *error = "Nothing to find";
        return nullptr;
    }
    std::string pattern = query.regex ? query.pattern : escapeRegex(query.pattern);
    if (query.wholeWords)
        pattern = "(?<![\\w])(?:" + pattern + ")(?![\\w])";
    std::uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF | PCRE2_UCP | PCRE2_MULTILINE;
    if (!query.matchCase)
        options |= PCRE2_CASELESS;

    pcre2_compile_context* context = pcre2_compile_context_create(nullptr);
    pcre2_set_newline(context, PCRE2_NEWLINE_ANYCRLF);
    int code = 0;
    PCRE2_SIZE offset = 0;
    pcre2_code* compiled = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(), options, &code,
                                         &offset, context);
    pcre2_compile_context_free(context);
    if (!compiled) {
        if (error) {
            PCRE2_UCHAR message[256];
            pcre2_get_error_message(code, message, sizeof message);
            *error = reinterpret_cast<const char*>(message);
        }
        return nullptr;
    }
    pcre2_jit_compile(compiled, PCRE2_JIT_COMPLETE); // falls back to the interpreter where there's no JIT
    std::unique_ptr<Matcher> matcher(new Matcher);
    matcher->code_ = std::make_unique<Code>();
    matcher->code_->code = compiled;
    matcher->query_ = query;
    return matcher;
}

std::vector<MatchRange> Matcher::findAll(std::string_view text, std::size_t limit, std::size_t from) const
{
    std::vector<MatchRange> out;
    MatchData match(code_->code);
    const auto subject = reinterpret_cast<PCRE2_SPTR>(text.data());
    std::size_t at = from;
    while (at <= text.size() && out.size() < limit) {
        const int found = pcre2_match(code_->code, subject, text.size(), at, 0, match.data, nullptr);
        if (found < 0)
            break;
        const PCRE2_SIZE* ovector = pcre2_get_ovector_pointer(match.data);
        const std::size_t start = ovector[0], end = ovector[1];
        if (end > start) {
            out.push_back({start, end});
            at = end;
        } else {
            // An empty match: step over one character
            at = end + 1;
            while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80)
                ++at;
        }
    }
    return out;
}

std::optional<MatchRange> Matcher::findNext(std::string_view text, std::size_t from) const
{
    const auto all = findAll(text, 1, from);
    if (all.empty())
        return std::nullopt;
    return all.front();
}

std::string Matcher::expand(std::string_view text, MatchRange range, std::string_view replacement) const
{
    if (!query_.regex)
        return std::string(replacement);
    // Match again where it was, to get the groups
    MatchData match(code_->code);
    const int found = pcre2_match(code_->code, reinterpret_cast<PCRE2_SPTR>(text.data()), text.size(), range.first,
                                  PCRE2_ANCHORED, match.data, nullptr);
    if (found < 0)
        return std::string(replacement);
    const PCRE2_SIZE* ovector = pcre2_get_ovector_pointer(match.data);
    const std::uint32_t groups = pcre2_get_ovector_count(match.data);
    auto group = [&](std::uint32_t n) -> std::string_view {
        if (n >= groups || ovector[2 * n] == PCRE2_UNSET)
            return {};
        return text.substr(ovector[2 * n], ovector[2 * n + 1] - ovector[2 * n]);
    };

    std::string out;
    for (std::size_t i = 0; i < replacement.size(); ++i) {
        const char c = replacement[i];
        if (c == '\\' && i + 1 < replacement.size()) {
            const char next = replacement[++i];
            out += next == 'n' ? '\n' : next == 't' ? '\t' : next == 'r' ? '\r' : next;
            continue;
        }
        if (c != '$' || i + 1 >= replacement.size()) {
            out += c;
            continue;
        }
        const char next = replacement[i + 1];
        if (next == '$') {
            out += '$';
            ++i;
        } else if (std::isdigit(static_cast<unsigned char>(next))) {
            std::uint32_t n = 0;
            std::size_t j = i + 1;
            while (j < replacement.size() && std::isdigit(static_cast<unsigned char>(replacement[j])) && n < 100)
                n = n * 10 + std::uint32_t(replacement[j++] - '0');
            out += group(n);
            i = j - 1;
        } else if (next == '{') {
            const std::size_t close = replacement.find('}', i + 2);
            if (close == std::string_view::npos) {
                out += c;
                continue;
            }
            const std::string name(replacement.substr(i + 2, close - i - 2));
            int number = -1;
            if (!name.empty() && std::all_of(name.begin(), name.end(), [](char d) { return std::isdigit(static_cast<unsigned char>(d)); }))
                number = std::stoi(name);
            else
                number = pcre2_substring_number_from_name(code_->code, reinterpret_cast<PCRE2_SPTR>(name.c_str()));
            if (number >= 0)
                out += group(std::uint32_t(number));
            i = close;
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace cm
