#include "Semantic.hpp"

#include <algorithm>

namespace cm {

using Json = nlohmann::json;

namespace {

std::vector<std::string> strings(const Json& list)
{
    std::vector<std::string> out;
    if (list.is_array())
        for (const Json& s : list)
            out.push_back(s.is_string() ? s.get<std::string>() : std::string());
    return out;
}

bool has(std::uint32_t modifiers, const SemanticLegend& legend, const char* name)
{
    for (std::size_t i = 0; i < legend.modifiers.size() && i < 32; ++i)
        if ((modifiers & (1u << i)) && legend.modifiers[i] == name)
            return true;
    return false;
}

} // namespace

SemanticLegend parseLegend(const Json& provider)
{
    SemanticLegend legend;
    if (!provider.is_object() || !provider.contains("legend") || !provider["legend"].is_object())
        return legend;
    legend.types = strings(provider["legend"].value("tokenTypes", Json()));
    legend.modifiers = strings(provider["legend"].value("tokenModifiers", Json()));
    return legend;
}

std::vector<SemanticToken> decodeSemanticTokens(const Json& result)
{
    std::vector<SemanticToken> out;
    if (!result.is_object() || !result.contains("data") || !result["data"].is_array())
        return out;
    const Json& data = result["data"];
    if (data.size() % 5 != 0)
        return out;
    out.reserve(data.size() / 5);
    int line = 0, character = 0;
    for (std::size_t i = 0; i < data.size(); i += 5) {
        long long v[5];
        for (int k = 0; k < 5; ++k) {
            if (!data[i + k].is_number_integer() || data[i + k].get<long long>() < 0 || data[i + k].get<long long>() > 0xFFFFFFFFll)
                return {};
            v[k] = data[i + k].get<long long>();
        }
        // Relative to the token before: a new line starts the character count again
        if (v[0] > 0) {
            line += int(v[0]);
            character = int(v[1]);
        } else {
            character += int(v[1]);
        }
        out.push_back({line, character, int(v[2]), int(v[3]), std::uint32_t(v[4])});
    }
    return out;
}

std::string captureForToken(const std::string& type, std::uint32_t modifiers, const SemanticLegend& legend)
{
    if (type == "namespace")
        return "namespace";
    if (type == "type" || type == "class" || type == "enum" || type == "interface" || type == "struct" ||
        type == "typeParameter" || type == "concept")
        return "type";
    if (type == "parameter")
        return "variable.parameter";
    if (type == "variable")
        return has(modifiers, legend, "readonly") && has(modifiers, legend, "static") ? "constant" : "variable";
    if (type == "property")
        return "property";
    if (type == "enumMember")
        return "constant";
    if (type == "function")
        return "function";
    if (type == "method")
        return "function.method";
    if (type == "macro")
        return "macro";
    // clangd marks code an #if leaves out as a comment
    if (type == "comment")
        return "comment";
    return {};
}

std::vector<LspInlayHint> parseInlayHints(const Json& result)
{
    std::vector<LspInlayHint> out;
    if (!result.is_array())
        return out;
    for (const Json& h : result) {
        if (!h.is_object() || !h.contains("position") || !h["position"].is_object())
            continue;
        LspInlayHint hint;
        const Json& p = h["position"];
        const Json line = p.value("line", Json()), character = p.value("character", Json());
        if (!line.is_number_integer() || !character.is_number_integer())
            continue;
        hint.position = {std::max(0, line.get<int>()), std::max(0, character.get<int>())};
        const Json label = h.value("label", Json());
        if (label.is_string()) {
            hint.label = label.get<std::string>();
        } else if (label.is_array()) {
            for (const Json& part : label)
                if (part.is_object() && part.contains("value") && part["value"].is_string())
                    hint.label += part["value"].get<std::string>();
        }
        // One line only: the editor draws it inside the line
        std::replace(hint.label.begin(), hint.label.end(), '\n', ' ');
        if (hint.label.empty())
            continue;
        const Json kind = h.value("kind", Json());
        hint.kind = kind.is_number_integer() ? kind.get<int>() : 0;
        const Json left = h.value("paddingLeft", Json(false)), right = h.value("paddingRight", Json(false));
        hint.paddingLeft = left.is_boolean() && left.get<bool>();
        hint.paddingRight = right.is_boolean() && right.get<bool>();
        out.push_back(std::move(hint));
    }
    return out;
}

} // namespace cm
