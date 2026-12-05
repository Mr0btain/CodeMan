#include "Hierarchy.hpp"

#include "lsp/WorkspaceEdit.hpp"

namespace cm {

using Json = nlohmann::json;

std::optional<HierarchyItem> parseHierarchyItem(const Json& item)
{
    if (!item.is_object())
        return std::nullopt;
    const Json name = item.value("name", Json()), uri = item.value("uri", Json());
    const Json range = item.value("range", Json()), selection = item.value("selectionRange", Json());
    if (!name.is_string() || !uri.is_string() || !range.is_object() || !selection.is_object())
        return std::nullopt;
    HierarchyItem out;
    out.name = name.get<std::string>();
    out.uri = uri.get<std::string>();
    if (out.name.empty() || out.uri.empty())
        return std::nullopt;
    const Json kind = item.value("kind", Json()), detail = item.value("detail", Json());
    out.kind = kind.is_number_integer() ? kind.get<int>() : 0;
    out.detail = detail.is_string() ? detail.get<std::string>() : std::string();
    out.range = parseRange(range);
    out.selectionRange = parseRange(selection);
    out.raw = item;
    return out;
}

std::vector<HierarchyItem> parseHierarchyItems(const Json& result)
{
    std::vector<HierarchyItem> out;
    if (result.is_array())
        for (const Json& item : result)
            if (auto parsed = parseHierarchyItem(item))
                out.push_back(std::move(*parsed));
    return out;
}

std::vector<HierarchyCall> parseHierarchyCalls(const Json& result, bool incoming)
{
    std::vector<HierarchyCall> out;
    if (!result.is_array())
        return out;
    for (const Json& call : result) {
        if (!call.is_object())
            continue;
        auto item = parseHierarchyItem(call.value(incoming ? "from" : "to", Json()));
        if (!item)
            continue;
        HierarchyCall c{std::move(*item), {}};
        const Json ranges = call.value("fromRanges", Json());
        if (ranges.is_array())
            for (const Json& r : ranges)
                if (r.is_object())
                    c.ranges.push_back(parseRange(r));
        out.push_back(std::move(c));
    }
    return out;
}

const char* symbolKindLetter(int kind)
{
    switch (kind) {
    case 2:  // module
    case 3:  // namespace
    case 4:  // package
        return "N";
    case 5:  // class
    case 11: // interface
        return "C";
    case 23: // struct
        return "S";
    case 10: // enum
        return "E";
    case 26: // type parameter
        return "T";
    case 6:  // method
    case 9:  // constructor
    case 12: // function
    case 24: // event
    case 25: // operator
        return "f";
    case 7:  // property
    case 8:  // field
    case 13: // variable
    case 14: // constant
    case 22: // enum member
        return "v";
    default:
        return "•";
    }
}

} // namespace cm
