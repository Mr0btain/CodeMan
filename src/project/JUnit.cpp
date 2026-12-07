#include "JUnit.hpp"

#include <cstdlib>
#include <algorithm>
#include <fstream>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** XML's entities and character references, decoded */
std::string decode(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            out += text[i];
            continue;
        }
        const std::size_t end = text.find(';', i);
        if (end == std::string_view::npos || end - i > 10) {
            out += text[i];
            continue;
        }
        const std::string_view entity = text.substr(i + 1, end - i - 1);
        if (entity == "lt")
            out += '<';
        else if (entity == "gt")
            out += '>';
        else if (entity == "amp")
            out += '&';
        else if (entity == "quot")
            out += '"';
        else if (entity == "apos")
            out += '\'';
        else if (!entity.empty() && entity[0] == '#') {
            const bool hex = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');
            const unsigned long code = std::strtoul(std::string(entity.substr(hex ? 2 : 1)).c_str(), nullptr, hex ? 16 : 10);
            // As UTF-8
            if (code < 0x80) {
                out += char(code);
            } else if (code < 0x800) {
                out += char(0xC0 | (code >> 6));
                out += char(0x80 | (code & 0x3F));
            } else if (code < 0x10000) {
                out += char(0xE0 | (code >> 12));
                out += char(0x80 | ((code >> 6) & 0x3F));
                out += char(0x80 | (code & 0x3F));
            } else {
                out += char(0xF0 | (code >> 18));
                out += char(0x80 | ((code >> 12) & 0x3F));
                out += char(0x80 | ((code >> 6) & 0x3F));
                out += char(0x80 | (code & 0x3F));
            }
        } else {
            out.append(text.substr(i, end - i + 1));
        }
        i = end;
    }
    return out;
}

/** An attribute's value in a start tag ("<testcase name=\"x\" ...>"), decoded; empty if it isn't there */
std::string attribute(std::string_view tag, std::string_view name)
{
    for (std::size_t at = tag.find(name); at != std::string_view::npos; at = tag.find(name, at + 1)) {
        // A whole attribute name: a space before, "=" after
        if (at == 0 || (tag[at - 1] != ' ' && tag[at - 1] != '\t' && tag[at - 1] != '\n' && tag[at - 1] != '\r'))
            continue;
        std::size_t i = at + name.size();
        while (i < tag.size() && tag[i] == ' ')
            ++i;
        if (i >= tag.size() || tag[i] != '=')
            continue;
        ++i;
        while (i < tag.size() && tag[i] == ' ')
            ++i;
        if (i >= tag.size() || (tag[i] != '"' && tag[i] != '\''))
            continue;
        const char quote = tag[i];
        const std::size_t end = tag.find(quote, i + 1);
        if (end == std::string_view::npos)
            return {};
        return decode(tag.substr(i + 1, end - i - 1));
    }
    return {};
}

/** An element's text: its CDATA as is, the rest decoded */
std::string elementText(std::string_view body)
{
    std::string out;
    for (std::size_t i = 0; i < body.size();) {
        const std::size_t cdata = body.find("<![CDATA[", i);
        if (cdata == std::string_view::npos) {
            out += decode(body.substr(i));
            break;
        }
        out += decode(body.substr(i, cdata - i));
        const std::size_t end = body.find("]]>", cdata + 9);
        out.append(body.substr(cdata + 9, (end == std::string_view::npos ? body.size() : end) - cdata - 9));
        i = end == std::string_view::npos ? body.size() : end + 3;
    }
    return out;
}

/** The body of the element starting with the tag at [open] (empty for a self-closed one), and where it ends */
std::string_view elementBody(std::string_view xml, std::size_t open, std::string_view name, std::size_t& end)
{
    const std::size_t tagEnd = xml.find('>', open);
    if (tagEnd == std::string_view::npos) {
        end = xml.size();
        return {};
    }
    if (xml[tagEnd - 1] == '/') {
        end = tagEnd + 1;
        return {};
    }
    const std::string close = "</" + std::string(name) + ">";
    const std::size_t closeAt = xml.find(close, tagEnd);
    end = closeAt == std::string_view::npos ? xml.size() : closeAt + close.size();
    return xml.substr(tagEnd + 1, (closeAt == std::string_view::npos ? xml.size() : closeAt) - tagEnd - 1);
}

/** The next start tag named [name] at or after [from] ("<failure" but not "<failures") */
std::size_t findTag(std::string_view xml, std::string_view name, std::size_t from, std::size_t limit)
{
    const std::string open = "<" + std::string(name);
    for (std::size_t at = xml.find(open, from); at != std::string_view::npos && at < limit; at = xml.find(open, at + 1)) {
        const char after = at + open.size() < xml.size() ? xml[at + open.size()] : '>';
        if (after == ' ' || after == '>' || after == '/' || after == '\n' || after == '\t' || after == '\r')
            return at;
    }
    return std::string_view::npos;
}

} // namespace

std::vector<JUnitCase> parseJUnitXml(std::string_view xml)
{
    std::vector<JUnitCase> cases;
    std::size_t pos = 0;
    for (;;) {
        const std::size_t open = findTag(xml, "testcase", pos, xml.size());
        if (open == std::string_view::npos)
            break;
        const std::size_t tagEnd = xml.find('>', open);
        if (tagEnd == std::string_view::npos)
            break;
        const std::string_view tag = xml.substr(open, tagEnd - open);
        std::size_t end = 0;
        const std::string_view body = elementBody(xml, open, "testcase", end);
        JUnitCase c;
        c.className = attribute(tag, "classname");
        c.name = attribute(tag, "name");
        c.seconds = std::atof(attribute(tag, "time").c_str());
        for (const char* failure : {"failure", "error"}) {
            const std::size_t at = findTag(body, failure, 0, body.size());
            if (at == std::string_view::npos)
                continue;
            c.status = JUnitCase::Status::Failed;
            const std::size_t fTagEnd = body.find('>', at);
            c.message = attribute(body.substr(at, (fTagEnd == std::string_view::npos ? body.size() : fTagEnd) - at), "message");
            // Gradle puts the exception's class first ("org.opentest4j.AssertionFailedError: expected ..."): the
            // stack trace says that, the message is the rest
            if (const std::size_t colon = c.message.find(": "); colon != std::string::npos && colon > 0) {
                const std::string head = c.message.substr(0, colon);
                const bool qualified = head.find('.') != std::string::npos &&
                                       head.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$.") ==
                                           std::string::npos;
                auto endsWith = [&](const char* tail) {
                    const std::size_t n = std::char_traits<char>::length(tail);
                    return head.size() > n && head.compare(head.size() - n, n, tail) == 0;
                };
                if (qualified && (endsWith("Error") || endsWith("Exception") || endsWith("Failure")))
                    c.message.erase(0, colon + 2);
            }
            std::size_t fEnd = 0;
            c.output = elementText(elementBody(body, at, failure, fEnd));
            break;
        }
        if (c.status == JUnitCase::Status::Passed && findTag(body, "skipped", 0, body.size()) != std::string_view::npos)
            c.status = JUnitCase::Status::Skipped;
        for (const char* stream : {"system-out", "system-err"}) {
            const std::size_t at = findTag(body, stream, 0, body.size());
            if (at == std::string_view::npos)
                continue;
            std::size_t sEnd = 0;
            const std::string text = elementText(elementBody(body, at, stream, sEnd));
            if (!text.empty())
                c.output += (c.output.empty() || c.output.back() == '\n' ? "" : "\n") + text;
        }
        cases.push_back(std::move(c));
        pos = end > open ? end : open + 1;
    }
    return cases;
}

std::vector<fs::path> findJUnitReports(const fs::path& root, fs::file_time_type since)
{
    std::vector<fs::path> reports;
    std::error_code ec;
    // The project's folders a few deep, without the ones that are never modules
    std::vector<std::pair<fs::path, int>> folders = {{root, 0}};
    for (std::size_t i = 0; i < folders.size(); ++i) {
        const auto [folder, depth] = folders[i];
        for (const fs::path& reportDir : {folder / "build" / "test-results", folder / "target" / "surefire-reports",
                                          folder / "target" / "failsafe-reports"}) {
            if (!fs::is_directory(reportDir, ec))
                continue;
            for (fs::recursive_directory_iterator it(reportDir, ec), last; !ec && it != last; it.increment(ec)) {
                const fs::path& file = it->path();
                const std::string name = file.filename().string();
                if (name.rfind("TEST-", 0) != 0 || file.extension() != ".xml")
                    continue;
                if (since != fs::file_time_type{} && fs::last_write_time(file, ec) < since)
                    continue;
                reports.push_back(file);
            }
        }
        if (depth >= 3)
            continue;
        for (fs::directory_iterator it(folder, ec), last; !ec && it != last; it.increment(ec)) {
            if (!it->is_directory(ec))
                continue;
            const std::string name = it->path().filename().string();
            if (name.empty() || name[0] == '.' || name == "build" || name == "target" || name == "node_modules" ||
                name == "src" || name == "out" || name == "bin")
                continue;
            folders.emplace_back(it->path(), depth + 1);
        }
    }
    std::sort(reports.begin(), reports.end());
    return reports;
}

std::string javaTestFilter(const JUnitCase& test, bool maven)
{
    // JUnit 5 names a method with its parentheses; filters want the bare name
    std::string method = test.name;
    if (const std::size_t paren = method.find('('); paren != std::string::npos)
        method.erase(paren);
    return test.className + (maven ? "#" : ".") + method;
}

} // namespace cm
