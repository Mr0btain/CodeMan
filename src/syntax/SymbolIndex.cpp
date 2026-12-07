#include "SymbolIndex.hpp"

#include "core/Commands.hpp"
#include "core/TextBuffer.hpp"
#include "syntax/Syntax.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace cm {

namespace fs = std::filesystem;

bool isClassKind(std::string_view kind)
{
    return kind == "class" || kind == "struct" || kind == "enum" || kind == "union" || kind == "type" ||
           kind == "concept" || kind == "interface";
}

std::vector<Symbol> symbolsOf(const std::string& text, Syntax& syntax, const std::string& file)
{
    const TextBuffer buffer(text);
    syntax.parse(buffer);
    std::vector<Symbol> out;
    // The items holding the current one, by their ranges; only types and namespaces name a container
    struct Holder {
        std::size_t end;
        std::string name;
        bool names;
    };
    std::vector<Holder> holders;
    for (const OutlineItem& item : syntax.outline(buffer)) {
        while (!holders.empty() && holders.back().end <= item.start)
            holders.pop_back();
        if (!item.name.empty()) {
            Symbol s;
            s.name = item.name;
            s.kind = item.kind;
            for (const Holder& h : holders)
                if (h.names)
                    s.container += (s.container.empty() ? "" : "::") + h.name;
            s.file = file;
            s.offset = item.nameStart;
            s.line = buffer.lineOf(std::min(item.nameStart, buffer.length()));
            out.push_back(std::move(s));
        }
        holders.push_back({item.end, item.name, isClassKind(item.kind) || item.kind == "namespace"});
    }
    return out;
}

void SymbolIndex::set(std::map<std::string, FileEntry> files)
{
    files_ = std::move(files);
    count_ = 0;
    for (const auto& [file, entry] : files_)
        count_ += entry.symbols.size();
}

namespace {

bool equalsIgnoringCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

} // namespace

std::vector<SymbolIndex::Match> SymbolIndex::search(std::string_view query, bool classes, std::size_t count) const
{
    std::vector<Match> matches;
    while (!query.empty() && query.front() == ' ')
        query.remove_prefix(1);
    while (!query.empty() && query.back() == ' ')
        query.remove_suffix(1);
    if (query.empty())
        return matches;
    // "Circle::area" or "Circle.area": the last part is the name, the rest is matched against the container
    std::string_view name = query, container;
    for (std::string_view separator : {std::string_view("::"), std::string_view(".")}) {
        const std::size_t at = query.rfind(separator);
        if (at != std::string_view::npos) {
            name = query.substr(at + separator.size());
            container = query.substr(0, at);
            break;
        }
    }
    for (const auto& [file, entry] : files_)
        for (const Symbol& symbol : entry.symbols) {
            if (classes && !isClassKind(symbol.kind))
                continue;
            FuzzyMatch match = name.empty() ? FuzzyMatch{true, 0, {}} : fuzzyMatch(name, symbol.name);
            if (!match.matched)
                continue;
            if (!container.empty() && !fuzzyMatch(container, symbol.container).matched)
                continue;
            int score = match.score;
            if (equalsIgnoringCase(name, symbol.name))
                score += 100000;
            else if (symbol.name.size() > name.size() && equalsIgnoringCase(name, std::string_view(symbol.name).substr(0, name.size())))
                score += 50000;
            if (isClassKind(symbol.kind))
                score += 100;
            score -= int(std::min<std::size_t>(symbol.name.size(), 200));
            matches.push_back({&symbol, score, std::move(match.positions)});
        }
    std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        if (a.score != b.score)
            return a.score > b.score;
        return a.symbol->name < b.symbol->name;
    });
    if (matches.size() > count)
        matches.resize(count);
    return matches;
}

std::map<std::string, SymbolIndex::FileEntry> SymbolIndex::build(const fs::path& root, const std::vector<std::string>& files,
                                                                 const std::map<std::string, FileEntry>& previous,
                                                                 const std::function<Syntax*(const fs::path&)>& syntaxFor,
                                                                 const std::function<bool()>& cancelled)
{
    constexpr std::uintmax_t limit = 4u << 20;
    std::map<std::string, FileEntry> out;
    for (const std::string& file : files) {
        if (cancelled && cancelled())
            break;
        const fs::path path = root / fs::path(file);
        Syntax* syntax = syntaxFor(path);
        if (!syntax)
            continue;
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(path, ec);
        if (ec || size > limit)
            continue;
        const auto written = fs::last_write_time(path, ec);
        if (ec)
            continue;
        const std::int64_t time = std::int64_t(written.time_since_epoch().count());
        if (const auto it = previous.find(file); it != previous.end() && it->second.size == size && it->second.time == time) {
            out.emplace(file, it->second);
            continue;
        }
        std::ifstream in(path, std::ios::binary);
        std::string text(std::istreambuf_iterator<char>(in), {});
        FileEntry entry;
        entry.size = size;
        entry.time = time;
        entry.symbols = symbolsOf(text, *syntax, file);
        out.emplace(file, std::move(entry));
    }
    return out;
}

} // namespace cm
