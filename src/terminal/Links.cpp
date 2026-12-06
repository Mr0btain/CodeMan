#include "Links.hpp"

#include <cctype>

namespace cm {

namespace {

bool urlChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || std::string_view("-._~:/?#[]@!$&'*+,;=%").find(c) != std::string_view::npos;
}

bool pathChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || std::string_view("_./\\~+-@").find(c) != std::string_view::npos ||
           static_cast<unsigned char>(c) >= 0x80;
}

bool digit(char c) { return c >= '0' && c <= '9'; }

/** Reads digits at [i]; -1 if there are none */
int number(std::string_view text, std::size_t& i)
{
    const std::size_t start = i;
    int value = 0;
    while (i < text.size() && digit(text[i]) && i - start < 9)
        value = value * 10 + (text[i++] - '0');
    return i == start ? -1 : value;
}

/** A word that looks like a file: it has a folder separator or an extension, and isn't only dots or digits */
bool looksLikeFile(std::string_view word)
{
    if (word.empty() || word.find_first_not_of("./\\~-") == std::string_view::npos)
        return false;
    bool letter = false;
    for (char c : word)
        if (std::isalpha(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80)
            letter = true;
    if (!letter)
        return false;
    if (word.find('/') != std::string_view::npos || word.find('\\') != std::string_view::npos)
        return true;
    const std::size_t dot = word.rfind('.');
    return dot != std::string_view::npos && dot > 0 && dot + 1 < word.size() &&
           std::isalpha(static_cast<unsigned char>(word[dot + 1]));
}

} // namespace

std::vector<TextLink> findLinks(std::string_view text)
{
    std::vector<TextLink> out;
    std::size_t i = 0;
    while (i < text.size()) {
        // Web addresses
        bool found = false;
        for (std::string_view scheme : {"https://", "http://", "file://"}) {
            if (text.substr(i, scheme.size()) != scheme)
                continue;
            if (i > 0 && std::isalnum(static_cast<unsigned char>(text[i - 1])))
                break;
            std::size_t end = i + scheme.size();
            while (end < text.size() && urlChar(text[end]))
                ++end;
            // Punctuation that ends a sentence, or a bracket the address sits in, isn't part of it
            while (end > i + scheme.size() && std::string_view(".,;:!?)]'\"").find(text[end - 1]) != std::string_view::npos)
                --end;
            if (end > i + scheme.size()) {
                out.push_back({i, end, true, std::string(text.substr(i, end - i)), 0, 0});
                i = end;
                found = true;
            }
            break;
        }
        if (found)
            continue;
        if (!pathChar(text[i]) || (i > 0 && pathChar(text[i - 1]))) {
            ++i;
            continue;
        }
        // A word of path characters, at a word's start
        std::size_t end = i;
        // Windows drive letters: C:\x or C:/x
        if (end + 2 < text.size() && std::isalpha(static_cast<unsigned char>(text[end])) && text[end + 1] == ':' &&
            (text[end + 2] == '\\' || text[end + 2] == '/'))
            end += 2;
        while (end < text.size() && pathChar(text[end]))
            ++end;
        std::size_t wordEnd = end;
        while (wordEnd > i && (text[wordEnd - 1] == '.' || text[wordEnd - 1] == '-'))
            --wordEnd; // "see a.cpp." ends with a full stop
        const std::string_view word = text.substr(i, wordEnd - i);
        if (!looksLikeFile(word)) {
            i = end;
            continue;
        }
        TextLink link{i, wordEnd, false, std::string(word), 0, 0};
        std::size_t k = wordEnd;
        if (k == end && k + 1 < text.size() && text[k] == ':' && digit(text[k + 1])) {
            ++k;
            link.line = number(text, k);
            if (k + 1 < text.size() && text[k] == ':' && digit(text[k + 1])) {
                ++k;
                link.column = number(text, k);
            }
            link.end = k;
        } else if (k == end && k + 1 < text.size() && text[k] == '(' && digit(text[k + 1])) {
            std::size_t j = k + 1;
            const int line = number(text, j);
            int column = 0;
            if (j + 1 < text.size() && text[j] == ',' && digit(text[j + 1])) {
                ++j;
                column = number(text, j);
            }
            if (j < text.size() && text[j] == ')') {
                link.line = line;
                link.column = column;
                link.end = j + 1;
            }
        }
        out.push_back(std::move(link));
        i = std::max(end, out.back().end);
    }
    return out;
}

} // namespace cm
