#include "ext/PanelMarkup.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <set>

namespace cm {

namespace {

using Json = nlohmann::json;

/** What each element may have */
struct TagRule {
    std::set<std::string> attributes;
    /** Says something: text inside, and nothing else */
    bool text = false;
    /** Holds other elements */
    bool children = false;
};

const std::map<std::string, TagRule>& rules()
{
    static const std::map<std::string, TagRule> table = {
        {"column", {{"gap", "align"}, false, true}},
        {"row", {{"gap", "align", "wrap"}, false, true}},
        {"text", {{"style", "tone"}, true, false}},
        {"button", {{"variant", "icon", "on-click", "value", "disabled"}, true, false}},
        {"field", {{"name", "label", "placeholder", "value", "on-change", "on-submit", "disabled"}, false, false}},
        {"checkbox", {{"label", "checked", "on-change", "value", "disabled"}, false, false}},
        {"switch", {{"label", "checked", "on-change", "value", "disabled"}, false, false}},
        {"dropdown", {{"options", "value", "placeholder", "on-change", "disabled"}, false, false}},
        {"item", {{"title", "detail", "icon", "on-click", "value", "selected", "disabled"}, false, true}},
        {"notice", {{"kind", "title"}, true, false}},
        {"badge", {{"tone"}, true, false}},
        {"progress", {{"value"}, false, false}},
        {"separator", {{}, false, false}},
        {"empty", {{"title", "text", "icon", "action", "on-action"}, false, false}},
        {"for", {{"each"}, false, true}},
        {"if", {{"test", "not"}, false, true}},
    };
    return table;
}

bool isNameChar(char c)
{
    return std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '-';
}

/** Appends code point [cp] as UTF-8 */
void appendUtf8(std::string& out, unsigned long cp)
{
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    Parser(const std::string& text, const PanelLimits& limits) : s_(text), limits_(limits) {}

    std::string parse(PanelNode& root)
    {
        root = {};
        root.tag = "column";
        if (s_.size() > limits_.markupBytes)
            return "the markup is over " + std::to_string(limits_.markupBytes / 1024) + " KB";
        std::string error = content(root, 1);
        if (error.empty() && pos_ < s_.size())
            error = at("</" + closing_ + "> closes nothing");
        return error;
    }

private:
    std::string at(const std::string& what) const { return "line " + std::to_string(line_) + ": " + what; }

    void advance(std::size_t n)
    {
        for (std::size_t i = 0; i < n && pos_ < s_.size(); ++i)
            if (s_[pos_++] == '\n')
                ++line_;
    }

    bool startsWith(std::string_view what) const { return s_.compare(pos_, what.size(), what) == 0; }

    /** Text up to the next '<', with entities decoded */
    std::string decode(std::string_view raw, std::string& error) const
    {
        std::string out;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] != '&') {
                out += raw[i];
                continue;
            }
            const std::size_t end = raw.find(';', i);
            if (end == std::string_view::npos || end - i > 10) {
                error = at("an & starts an entity (&amp; for an &)");
                return {};
            }
            const std::string_view name = raw.substr(i + 1, end - i - 1);
            if (name == "lt")
                out += '<';
            else if (name == "gt")
                out += '>';
            else if (name == "amp")
                out += '&';
            else if (name == "quot")
                out += '"';
            else if (name == "apos")
                out += '\'';
            else if (name.size() > 1 && name[0] == '#') {
                const bool hex = name[1] == 'x';
                const std::string digits(name.substr(hex ? 2 : 1));
                char* stop = nullptr;
                const unsigned long cp = std::strtoul(digits.c_str(), &stop, hex ? 16 : 10);
                if (digits.empty() || *stop || cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    error = at("&" + std::string(name) + "; isn't a character");
                    return {};
                }
                appendUtf8(out, cp);
            } else {
                error = at("there's no entity &" + std::string(name) + ";");
                return {};
            }
            i = end;
        }
        return out;
    }

    /** Children of [parent] up to its end tag (or the end, for the root) */
    std::string content(PanelNode& parent, int depth)
    {
        while (pos_ < s_.size()) {
            if (startsWith("<!--")) {
                const std::size_t end = s_.find("-->", pos_ + 4);
                if (end == std::string::npos)
                    return at("a comment that doesn't end");
                advance(end + 3 - pos_);
                continue;
            }
            if (startsWith("</")) {
                std::size_t i = pos_ + 2;
                while (i < s_.size() && isNameChar(s_[i]))
                    ++i;
                closing_ = s_.substr(pos_ + 2, i - pos_ - 2);
                return {};
            }
            if (startsWith("<!") || startsWith("<?"))
                return at("only elements, text and comments: no <! or <?");
            if (s_[pos_] == '<') {
                PanelNode child;
                if (std::string error = element(child, depth); !error.empty())
                    return error;
                parent.children.push_back(std::move(child));
                continue;
            }
            const std::size_t end = std::min(s_.find('<', pos_), s_.size());
            const int line = line_;
            std::string error;
            std::string text = decode(std::string_view(s_).substr(pos_, end - pos_), error);
            if (!error.empty())
                return error;
            advance(end - pos_);
            PanelNode node;
            node.text = std::move(text);
            node.line = line;
            parent.children.push_back(std::move(node));
        }
        return {};
    }

    std::string element(PanelNode& node, int depth)
    {
        if (depth > limits_.depth)
            return at("elements are nested more than " + std::to_string(limits_.depth) + " deep");
        node.line = line_;
        advance(1);
        const std::size_t start = pos_;
        while (pos_ < s_.size() && isNameChar(s_[pos_]))
            advance(1);
        node.tag = s_.substr(start, pos_ - start);
        const auto rule = rules().find(node.tag);
        if (rule == rules().end())
            return at(node.tag.empty() ? "a < starts an element (&lt; for a <)" : "there's no element <" + node.tag + ">");
        // Attributes, to > or />
        for (;;) {
            while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_])))
                advance(1);
            if (pos_ >= s_.size())
                return at("<" + node.tag + "> doesn't end");
            if (startsWith("/>")) {
                advance(2);
                return check(node, rule->second);
            }
            if (s_[pos_] == '>') {
                advance(1);
                break;
            }
            const std::size_t nameStart = pos_;
            while (pos_ < s_.size() && isNameChar(s_[pos_]))
                advance(1);
            const std::string name = s_.substr(nameStart, pos_ - nameStart);
            if (name.empty() || pos_ >= s_.size() || s_[pos_] != '=')
                return at("an attribute of <" + node.tag + "> is name=\"value\"");
            advance(1);
            const char quote = pos_ < s_.size() ? s_[pos_] : 0;
            if (quote != '"' && quote != '\'')
                return at(name + "'s value needs quotes");
            const std::size_t end = s_.find(quote, pos_ + 1);
            if (end == std::string::npos)
                return at(name + "'s value doesn't end");
            if (!rule->second.attributes.count(name))
                return at("<" + node.tag + "> has no attribute " + name);
            if (node.attributes.count(name))
                return at(name + " is there twice");
            std::string error;
            std::string value = decode(std::string_view(s_).substr(pos_ + 1, end - pos_ - 1), error);
            if (!error.empty())
                return error;
            node.attributes[name] = std::move(value);
            advance(end + 1 - pos_);
        }
        if (std::string error = content(node, depth + 1); !error.empty())
            return error;
        if (pos_ >= s_.size())
            return "line " + std::to_string(node.line) + ": <" + node.tag + "> doesn't end";
        if (closing_ != node.tag)
            return at("</" + closing_ + "> where </" + node.tag + "> was expected");
        advance(2 + closing_.size());
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_])))
            advance(1);
        if (pos_ >= s_.size() || s_[pos_] != '>')
            return at("</" + node.tag + " needs a >");
        advance(1);
        closing_.clear();
        return check(node, rule->second);
    }

    /** What's inside fits the element */
    std::string check(PanelNode& node, const TagRule& rule)
    {
        const std::string where = "line " + std::to_string(node.line) + ": ";
        std::vector<PanelNode> kept;
        for (PanelNode& child : node.children) {
            const bool blank = child.tag.empty() && std::all_of(child.text.begin(), child.text.end(), [](unsigned char c) {
                                   return std::isspace(c);
                               });
            if (child.tag.empty() && !rule.text) {
                if (!blank)
                    return where + "<" + node.tag + "> can't hold text: put it in a <text>";
                continue;
            }
            if (!child.tag.empty() && !rule.children)
                return where + "<" + node.tag + "> " + (rule.text ? "holds only text" : "holds nothing");
            kept.push_back(std::move(child));
        }
        node.children = std::move(kept);
        if (node.tag == "for") {
            const std::string each = node.attributes["each"];
            const std::size_t in = each.find(" in ");
            if (in == std::string::npos || in == 0)
                return where + "<for each=\"name in path\">";
        }
        if (node.tag == "if" && node.attributes.count("test") == node.attributes.count("not"))
            return where + "<if> has a test=\"path\" or a not=\"path\"";
        return {};
    }

    const std::string& s_;
    const PanelLimits& limits_;
    std::size_t pos_ = 0;
    int line_ = 1;
    std::string closing_;
};

/** Loop variables, innermost last */
using Scope = std::vector<std::pair<std::string, const Json*>>;

std::string trim(const std::string& s)
{
    const std::size_t from = s.find_first_not_of(" \t\r\n");
    if (from == std::string::npos)
        return {};
    return s.substr(from, s.find_last_not_of(" \t\r\n") - from + 1);
}

const Json& nullJson()
{
    static const Json none;
    return none;
}

/** The value at [path]: a loop variable's first, then the data's; null if there's none. Not a copy */
const Json& lookup(const std::string& path, const Json& data, const Scope& scope)
{
    std::vector<std::string> parts;
    std::size_t from = 0;
    for (;;) {
        const std::size_t dot = path.find('.', from);
        parts.push_back(path.substr(from, dot == std::string::npos ? std::string::npos : dot - from));
        if (dot == std::string::npos)
            break;
        from = dot + 1;
    }
    const Json* at = nullptr;
    for (auto it = scope.rbegin(); it != scope.rend() && !at; ++it)
        if (it->first == parts[0])
            at = it->second;
    std::size_t i = at ? 1 : 0;
    if (!at)
        at = &data;
    for (; i < parts.size(); ++i) {
        const std::string& part = parts[i];
        if (at->is_object()) {
            const auto found = at->find(part);
            if (found == at->end())
                return nullJson();
            at = &*found;
        } else if (at->is_array() && !part.empty() &&
                   std::all_of(part.begin(), part.end(), [](unsigned char c) { return std::isdigit(c); })) {
            // Too big to be an index is past the end, not an exception
            std::size_t index = 0;
            const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), index);
            if (error != std::errc() || end != part.data() + part.size() || index >= at->size())
                return nullJson();
            at = &(*at)[index];
        } else {
            return nullJson();
        }
    }
    return *at;
}

std::string toText(const Json& value)
{
    if (value.is_null())
        return {};
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return value.get<bool>() ? "true" : "false";
    return value.dump();
}

bool truthy(const Json& value)
{
    if (value.is_null())
        return false;
    if (value.is_boolean())
        return value.get<bool>();
    if (value.is_number())
        return value.get<double>() != 0;
    if (value.is_string() || value.is_array() || value.is_object())
        return !value.empty();
    return true;
}

/** A path given bare or in braces ("files" or "{{files}}") */
std::string pathOf(const std::string& value)
{
    std::string path = trim(value);
    if (path.size() >= 4 && path.compare(0, 2, "{{") == 0 && path.compare(path.size() - 2, 2, "}}") == 0)
        path = trim(path.substr(2, path.size() - 4));
    return path;
}

struct Renderer {
    const Json& data;
    const PanelLimits& limits;
    std::size_t count = 0;
    std::size_t steps = 0;
    std::size_t bytes = 0;
    std::string budgetError;

    /** False once rendering has done too much; the error says what */
    bool step()
    {
        if (++steps <= limits.steps)
            return true;
        if (budgetError.empty())
            budgetError = "too much to render: loops and conditions went over " + std::to_string(limits.steps) + " steps";
        return false;
    }

    /** [piece] counted against the output limit; false once it's over */
    bool spend(std::size_t piece)
    {
        bytes += piece;
        if (bytes <= limits.outputBytes)
            return true;
        if (budgetError.empty())
            budgetError = "too much to render: more than " + std::to_string(limits.outputBytes / (1024 * 1024)) +
                          " MB of text filled in";
        return false;
    }

    /** [text] with each "{{path}}" replaced by its value; [ok] false once over the limits */
    std::string fill(const std::string& text, const Scope& scope, bool& ok)
    {
        std::string out;
        std::size_t from = 0;
        for (;;) {
            const std::size_t open = text.find("{{", from);
            const std::size_t close = open == std::string::npos ? std::string::npos : text.find("}}", open + 2);
            if (close == std::string::npos) {
                ok = ok && spend(text.size() - from);
                if (ok)
                    out.append(text, from);
                return out;
            }
            if (!(ok = ok && spend(open - from)))
                return out;
            out.append(text, from, open - from);
            const Json& value = lookup(trim(text.substr(open + 2, close - open - 2)), data, scope);
            // Strings are measured before they're copied
            if (!(ok = spend(value.is_string() ? value.get_ref<const std::string&>().size() : 0)))
                return out;
            std::string piece = toText(value);
            if (!value.is_string() && !(ok = spend(piece.size())))
                return out;
            out += piece;
            from = close + 2;
        }
    }

    std::string children(const PanelNode& node, PanelElement& out, Scope& scope)
    {
        for (const PanelNode& child : node.children)
            if (std::string error = one(child, out, scope); !error.empty())
                return error;
        return {};
    }

    std::string one(const PanelNode& node, PanelElement& parent, Scope& scope)
    {
        if (!step())
            return budgetError;
        bool ok = true;
        if (node.tag.empty()) {
            parent.text += fill(node.text, scope, ok);
            return ok ? std::string() : budgetError;
        }
        if (node.tag == "if") {
            const auto test = node.attributes.find("test");
            const bool show = test != node.attributes.end() ? truthy(lookup(pathOf(test->second), data, scope))
                                                            : !truthy(lookup(pathOf(node.attributes.at("not")), data, scope));
            return show ? children(node, parent, scope) : std::string();
        }
        if (node.tag == "for") {
            const std::string each = node.attributes.at("each");
            const std::size_t in = each.find(" in ");
            const std::string name = trim(each.substr(0, in));
            const Json& items = lookup(pathOf(each.substr(in + 4)), data, scope);
            if (!items.is_array())
                return {};
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (!step())
                    return budgetError;
                const Json index = i;
                scope.emplace_back("index", &index);
                scope.emplace_back(name, &items[i]);
                std::string error = children(node, parent, scope);
                scope.pop_back();
                scope.pop_back();
                if (!error.empty())
                    return error;
            }
            return {};
        }
        if (++count > limits.elements)
            return "more than " + std::to_string(limits.elements) + " elements";
        PanelElement element;
        element.tag = node.tag;
        for (const auto& [name, value] : node.attributes)
            if (name != "options")
                element.attributes[name] = fill(value, scope, ok);
        if (!ok)
            return budgetError;
        // A dropdown's options: an array of strings, or of {value, label}
        if (node.tag == "dropdown")
            if (const auto options = node.attributes.find("options"); options != node.attributes.end()) {
                const Json& list = lookup(pathOf(options->second), data, scope);
                if (list.is_array() && list.size() > limits.elements - std::min(count, limits.elements))
                    return "more than " + std::to_string(limits.elements) + " elements";
                for (const Json& option : list.is_array() ? list : nullJson()) {
                    if (!step())
                        return budgetError;
                    PanelElement entry;
                    entry.tag = "option";
                    if (option.is_object()) {
                        entry.attributes["value"] = toText(option.value("value", Json()));
                        entry.text = toText(option.value("label", option.value("value", Json())));
                    } else {
                        entry.attributes["value"] = toText(option);
                        entry.text = toText(option);
                    }
                    if (!spend(entry.text.size() + entry.attributes["value"].size()))
                        return budgetError;
                    ++count;
                    element.children.push_back(std::move(entry));
                }
            }
        if (std::string error = children(node, element, scope); !error.empty())
            return error;
        parent.children.push_back(std::move(element));
        return {};
    }
};

} // namespace

std::string parsePanel(const std::string& markup, PanelNode& root, const PanelLimits& limits)
{
    Parser parser(markup, limits);
    return parser.parse(root);
}

std::string renderPanel(const PanelNode& root, const nlohmann::json& data, PanelElement& out, const PanelLimits& limits)
{
    out = {};
    out.tag = root.tag;
    Renderer renderer{data, limits};
    Scope scope;
    return renderer.children(root, out, scope);
}

const std::vector<std::string>& panelTags()
{
    static const std::vector<std::string> tags = [] {
        std::vector<std::string> out;
        for (const auto& [tag, rule] : rules())
            out.push_back(tag);
        return out;
    }();
    return tags;
}

} // namespace cm
