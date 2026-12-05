#include "Markdown.hpp"

#include "ui/Listen.hpp"

#include <cctype>
#include <sstream>

namespace cm {

namespace {

/** `code`, **bold** and backslash escapes, in one line of markdown */
std::string inlineMarkdown(const std::string& text)
{
    std::string out, plain;
    auto flush = [&] {
        out += escapeRml(plain);
        plain.clear();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size() && std::ispunct(static_cast<unsigned char>(text[i + 1]))) {
            plain += text[++i];
        } else if (c == '`') {
            const std::size_t end = text.find('`', i + 1);
            if (end == std::string::npos) {
                plain += c;
                continue;
            }
            flush();
            out += "<span class=\"cm-hover-mono\">" + escapeRml(text.substr(i + 1, end - i - 1)) + "</span>";
            i = end;
        } else if (c == '*' && i + 1 < text.size() && text[i + 1] == '*') {
            const std::size_t end = text.find("**", i + 2);
            if (end == std::string::npos) {
                plain += c;
                continue;
            }
            flush();
            out += "<span class=\"cm-hover-bold\">" + inlineMarkdown(text.substr(i + 2, end - i - 2)) + "</span>";
            i = end + 1;
        } else {
            plain += c;
        }
    }
    flush();
    return out;
}

} // namespace

/** Markdown without its markup, for hoverText() */
std::string markdownToPlainText(const std::string& markdown)
{
    std::string out;
    for (char c : markdown)
        if (c != '`' && c != '*' && c != '\\' && c != '#')
            out += c;
    return out;
}


std::string lspMarkupToMarkdown(const nlohmann::json& contents)
{
    if (contents.is_string())
        return contents.get<std::string>();
    if (contents.is_object()) {
        if (contents.contains("kind")) // MarkupContent
            return contents.value("value", "");
        if (contents.contains("language")) // a MarkedString with a language: a code block
            return "```" + contents.value("language", "") + "\n" + contents.value("value", "") + "\n```";
        return contents.value("value", "");
    }
    if (contents.is_array()) {
        std::string out;
        for (const nlohmann::json& part : contents) {
            const std::string piece = lspMarkupToMarkdown(part);
            if (piece.empty())
                continue;
            if (!out.empty())
                out += "\n\n---\n\n";
            out += piece;
        }
        return out;
    }
    return {};
}

std::string markdownToRml(const std::string& markdown)
{
    std::istringstream in(markdown);
    std::string line, rml, paragraph, code;
    bool inCode = false;
    // Lines of the paragraph so far, already converted; a line ending in two spaces breaks there
    bool hardBreak = false;
    auto endParagraph = [&] {
        if (!paragraph.empty())
            rml += "<div class=\"cm-hover-text\">" + paragraph + "</div>";
        paragraph.clear();
        hardBreak = false;
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("```", 0) == 0) {
            if (inCode) {
                rml += "<div class=\"cm-hover-code tm-numeric\">" + code + "</div>";
                code.clear();
            } else {
                endParagraph();
            }
            inCode = !inCode;
            continue;
        }
        if (inCode) {
            if (!code.empty())
                code += "<br/>";
            // Keep indentation: spaces as non-breaking ones
            std::string escaped = escapeRml(line);
            std::string kept;
            std::size_t i = 0;
            for (; i < escaped.size() && escaped[i] == ' '; ++i)
                kept += "&#160;";
            code += kept + escaped.substr(i);
            continue;
        }
        std::string trimmed = line;
        trimmed.erase(0, trimmed.find_first_not_of(' ') == std::string::npos ? trimmed.size() : trimmed.find_first_not_of(' '));
        const bool breaks = line.size() >= 2 && line.compare(line.size() - 2, 2, "  ") == 0;
        while (!trimmed.empty() && trimmed.back() == ' ')
            trimmed.pop_back();
        if (trimmed.empty()) {
            endParagraph();
        } else if (trimmed == "---" || trimmed == "***" || trimmed == "___") {
            endParagraph();
            rml += "<div class=\"cm-hover-rule\"/>";
        } else if (trimmed[0] == '#') {
            endParagraph();
            // "###" alone is a heading with no text: nothing to show
            const std::size_t text = trimmed.find_first_not_of("# ");
            if (text != std::string::npos)
                rml += "<div class=\"cm-hover-title tm-label\">" + inlineMarkdown(trimmed.substr(text)) + "</div>";
        } else if (trimmed.rfind("- ", 0) == 0 || trimmed.rfind("* ", 0) == 0) {
            endParagraph();
            rml += "<div class=\"cm-hover-text\">• " + inlineMarkdown(trimmed.substr(2)) + "</div>";
        } else {
            if (!paragraph.empty())
                paragraph += hardBreak ? "<br/>" : " ";
            paragraph += inlineMarkdown(trimmed);
            hardBreak = breaks;
        }
    }
    if (inCode && !code.empty())
        rml += "<div class=\"cm-hover-code tm-numeric\">" + code + "</div>";
    endParagraph();
    // A rule at either end separates nothing
    const std::string rule = "<div class=\"cm-hover-rule\"/>";
    while (rml.rfind(rule, 0) == 0)
        rml.erase(0, rule.size());
    while (rml.size() >= rule.size() && rml.compare(rml.size() - rule.size(), rule.size(), rule) == 0)
        rml.erase(rml.size() - rule.size());
    return rml;
}

} // namespace cm
