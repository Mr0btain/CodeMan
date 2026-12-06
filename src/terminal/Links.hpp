#pragma once

// Links in a terminal's line: web addresses, and places in files ("src/a.cpp:12:5", "a.cpp(12)", "include/x.hpp")
// as compilers, test frameworks, grep and ls print them. Which file references are real (the file exists) is the
// caller's to check.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct TextLink {
    /** Bytes of the line */
    std::size_t begin = 0, end = 0;
    /** A web address; otherwise a file */
    bool url = false;
    /** The address, or the file as written (relative or absolute, "~/" kept) */
    std::string target;
    /** From 1; 0 when none is given */
    int line = 0;
    int column = 0;
};

std::vector<TextLink> findLinks(std::string_view text);

} // namespace cm
