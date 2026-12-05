#include "Completion.hpp"

#include "core/Commands.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace cm {

using Json = nlohmann::json;

namespace {

LspPosition position(const Json& p)
{
    return p.is_object() ? LspPosition{p.value("line", 0), p.value("character", 0)} : LspPosition{};
}

std::optional<LspTextEdit> textEdit(const Json& e)
{
    if (!e.is_object())
        return std::nullopt;
    LspTextEdit edit;
    edit.newText = e.value("newText", "");
    // TextEdit has "range"; InsertReplaceEdit has "insert" and "replace" (we take insert)
    const Json range = e.contains("range") ? e["range"] : e.value("insert", Json());
    if (!range.is_object())
        return std::nullopt;
    edit.range = {position(range.value("start", Json())), position(range.value("end", Json()))};
    return edit;
}

std::string documentation(const Json& d)
{
    if (d.is_string())
        return d.get<std::string>();
    if (d.is_object())
        return d.value("value", "");
    return {};
}

} // namespace

CompletionItem parseCompletionItem(const Json& j)
{
    CompletionItem item;
    if (!j.is_object())
        return item;
    try {
    item.raw = j;
    item.label = j.value("label", "");
    // clangd puts a space or a bullet in front of labels to align them; that's not part of the name
    while (!item.label.empty() && (item.label[0] == ' ' || item.label.rfind("•", 0) == 0))
        item.label.erase(0, item.label[0] == ' ' ? 1 : std::string("•").size());
    item.detail = j.value("detail", "");
    if (j.contains("labelDetails") && j["labelDetails"].is_object()) {
        const Json& details = j["labelDetails"];
        if (item.detail.empty())
            item.detail = details.value("description", "");
    }
    item.kind = j.value("kind", 0);
    item.sortText = j.value("sortText", "");
    item.filterText = j.value("filterText", "");
    item.insertText = j.value("insertText", "");
    item.snippet = j.value("insertTextFormat", 1) == 2;
    item.textEdit = j.contains("textEdit") ? textEdit(j["textEdit"]) : std::nullopt;
    for (const Json& e : j.value("additionalTextEdits", Json::array()))
        if (auto edit = textEdit(e))
            item.additionalTextEdits.push_back(std::move(*edit));
    item.documentation = documentation(j.value("documentation", Json()));
    item.deprecated = j.value("deprecated", false);
    if (j.contains("tags") && j["tags"].is_array())
        for (const Json& tag : j["tags"])
            item.deprecated = item.deprecated || (tag.is_number() && tag.get<int>() == 1);
    } catch (const Json::exception&) {
        return {}; // a field of the wrong type: no label, so it's dropped
    }
    return item;
}

void mergeResolved(CompletionItem& item, const Json& resolved)
{
    if (!resolved.is_object())
        return;
    const CompletionItem more = parseCompletionItem(resolved);
    if (!more.documentation.empty())
        item.documentation = more.documentation;
    if (!more.detail.empty())
        item.detail = more.detail;
    if (!more.additionalTextEdits.empty())
        item.additionalTextEdits = more.additionalTextEdits;
}

CompletionList parseCompletionList(const Json& result)
{
    CompletionList list;
    const Json* items = nullptr;
    if (result.is_array()) {
        items = &result;
    } else if (result.is_object()) {
        list.incomplete = result.value("isIncomplete", false);
        if (result.contains("items") && result["items"].is_array())
            items = &result["items"];
    }
    if (items)
        for (const Json& j : *items) {
            CompletionItem item = parseCompletionItem(j);
            if (!item.label.empty())
                list.items.push_back(std::move(item));
        }
    return list;
}

namespace {

/** Expands [s] from [i] until [stop] (a '}' closing a placeholder, or the end) */
struct SnippetParser {
    const std::string& s;
    std::size_t i = 0;
    std::string out;
    std::map<int, std::pair<std::size_t, std::size_t>> stops; // by number; the first of each number counts

    void parse(char stop)
    {
        while (i < s.size()) {
            const char c = s[i];
            if (stop && c == stop)
                return;
            if (c == '\\' && i + 1 < s.size() && (s[i + 1] == '$' || s[i + 1] == '}' || s[i + 1] == '\\' || s[i + 1] == ',' || s[i + 1] == '|')) {
                out += s[i + 1];
                i += 2;
            } else if (c == '$' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
                ++i;
                const int n = number();
                stops.try_emplace(n, out.size(), out.size());
            } else if (c == '$' && i + 1 < s.size() && s[i + 1] == '{') {
                i += 2;
                placeholder();
            } else if (c == '$' && i + 1 < s.size() && (std::isalpha(static_cast<unsigned char>(s[i + 1])) || s[i + 1] == '_')) {
                ++i; // a variable: we know none, so it's empty
                while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_'))
                    ++i;
            } else {
                out += c;
                ++i;
            }
        }
    }

    int number()
    {
        int n = 0;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])))
            n = n * 10 + (s[i++] - '0');
        return n;
    }

    void placeholder()
    {
        if (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            const int n = number();
            const std::size_t start = out.size();
            if (i < s.size() && s[i] == ':') {
                ++i;
                parse('}');
            } else if (i < s.size() && s[i] == '|') {
                // A choice: the first one
                ++i;
                std::string first;
                bool done = false;
                while (i < s.size() && !(s[i] == '|' && i + 1 < s.size() && s[i + 1] == '}')) {
                    if (s[i] == '\\' && i + 1 < s.size()) {
                        if (!done)
                            first += s[i + 1];
                        i += 2;
                        continue;
                    }
                    if (s[i] == ',')
                        done = true;
                    else if (!done)
                        first += s[i];
                    ++i;
                }
                out += first;
                if (i < s.size())
                    ++i; // the '|'
            }
            if (i < s.size() && s[i] == '}')
                ++i;
            stops.try_emplace(n, start, out.size());
            return;
        }
        // ${name} or ${name:default}
        while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_'))
            ++i;
        if (i < s.size() && s[i] == ':') {
            ++i;
            parse('}');
        } else {
            while (i < s.size() && s[i] != '}')
                ++i;
        }
        if (i < s.size() && s[i] == '}')
            ++i;
    }
};

} // namespace

Snippet expandSnippet(const std::string& snippet)
{
    SnippetParser parser{snippet};
    parser.parse(0);
    Snippet out;
    out.text = std::move(parser.out);
    for (const auto& [n, range] : parser.stops)
        if (n != 0)
            out.stops.push_back(range);
    // $0 last; without one, the end
    const auto zero = parser.stops.find(0);
    out.stops.push_back(zero != parser.stops.end() ? zero->second : std::pair{out.text.size(), out.text.size()});
    return out;
}

std::vector<CompletionMatch> filterCompletions(const std::vector<CompletionItem>& items, const std::string& prefix)
{
    std::vector<CompletionMatch> out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const CompletionItem& item = items[i];
        if (prefix.empty()) {
            out.push_back({i, 0, {}});
            continue;
        }
        const FuzzyMatch match = fuzzyMatch(prefix, item.filterKey());
        if (!match.matched)
            continue;
        int score = match.score;
        // Typed exactly as the name starts: those first
        if (item.filterKey().compare(0, prefix.size(), prefix) == 0)
            score += 1000;
        if (item.deprecated)
            score -= 500;
        // Highlight in the label (filterText may differ; then by the label's own match)
        const FuzzyMatch inLabel = &item.filterKey() == &item.label ? match : fuzzyMatch(prefix, item.label);
        out.push_back({i, score, inLabel.positions});
    }
    std::stable_sort(out.begin(), out.end(), [&](const CompletionMatch& a, const CompletionMatch& b) {
        if (a.score != b.score)
            return a.score > b.score;
        const std::string& x = items[a.index].sortText.empty() ? items[a.index].label : items[a.index].sortText;
        const std::string& y = items[b.index].sortText.empty() ? items[b.index].label : items[b.index].sortText;
        return x < y;
    });
    return out;
}

std::optional<SignatureHelp> parseSignatureHelp(const Json& result)
{
    try {
    if (!result.is_object() || !result.contains("signatures") || !result["signatures"].is_array() ||
        result["signatures"].empty())
        return std::nullopt;
    SignatureHelp help;
    help.activeSignature = result.value("activeSignature", 0);
    help.activeParameter = result.value("activeParameter", 0);
    for (const Json& s : result["signatures"]) {
        SignatureHelp::Signature signature;
        signature.label = s.value("label", "");
        signature.documentation = documentation(s.value("documentation", Json()));
        std::size_t searchFrom = 0;
        for (const Json& p : s.value("parameters", Json::array())) {
            const Json label = p.value("label", Json());
            if (label.is_array() && label.size() == 2 && label[0].is_number_integer() && label[1].is_number_integer()) {
                auto clamp = [&](const Json& v) {
                    return std::size_t(std::clamp<long long>(v.get<long long>(), 0, (long long)signature.label.size()));
                };
                const std::size_t a = clamp(label[0]);
                const std::size_t b = clamp(label[1]);
                signature.parameters.push_back({a, std::max(a, b)});
            } else if (label.is_string()) {
                // A substring of the label: the next place it occurs
                const std::string text = label.get<std::string>();
                const std::size_t at = signature.label.find(text, searchFrom);
                if (at != std::string::npos) {
                    signature.parameters.push_back({at, at + text.size()});
                    searchFrom = at + text.size();
                } else {
                    signature.parameters.push_back({0, 0});
                }
            }
        }
        // A signature's own activeParameter wins
        if (s.contains("activeParameter") && s["activeParameter"].is_number_integer() &&
            int(help.signatures.size()) == help.activeSignature)
            help.activeParameter = s["activeParameter"].get<int>();
        help.signatures.push_back(std::move(signature));
    }
    help.activeSignature = std::clamp(help.activeSignature, 0, int(help.signatures.size()) - 1);
    return help;
    } catch (const Json::exception&) {
        return std::nullopt;
    }
}

} // namespace cm
