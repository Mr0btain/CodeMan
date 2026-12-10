#pragma once

// Colors the user writes in settings: #rgb, #rrggbb or #rrggbbaa

#include <tmui/theme/Types.hpp>

#include <optional>
#include <string_view>

namespace cm {

inline std::optional<tmui::Color> parseHexColor(std::string_view text)
{
    if (text.empty() || text.front() != '#')
        return std::nullopt;
    text.remove_prefix(1);
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    for (char c : text)
        if (digit(c) < 0)
            return std::nullopt;
    auto pair = [&](std::size_t at) { return std::uint8_t(digit(text[at]) * 16 + digit(text[at + 1])); };
    tmui::Color out;
    if (text.size() == 3) {
        out.r = std::uint8_t(digit(text[0]) * 17);
        out.g = std::uint8_t(digit(text[1]) * 17);
        out.b = std::uint8_t(digit(text[2]) * 17);
    } else if (text.size() == 6 || text.size() == 8) {
        out.r = pair(0);
        out.g = pair(2);
        out.b = pair(4);
        if (text.size() == 8)
            out.a = pair(6);
    } else {
        return std::nullopt;
    }
    return out;
}

} // namespace cm
