#pragma once

// The little markdown language servers write in hover text, for showing in RmlUi: paragraphs, hard line breaks,
// headings, rules, bullet items, fenced code blocks, `code`, **bold** and backslash escapes

#include <nlohmann/json.hpp>

#include <string>

namespace cm {

/** A hover's contents (MarkupContent, a MarkedString, or a list of them) as markdown */
std::string lspMarkupToMarkdown(const nlohmann::json& contents);
/** RML for a popup: cm-hover-* classes, with the kit's type classes for code and titles */
std::string markdownToRml(const std::string& markdown);
/** The text without its markup characters */
std::string markdownToPlainText(const std::string& markdown);

} // namespace cm
