// The user docs (docs/user) against the code they describe, so they can't drift: the keymap's table against
// Keymap::defaults(), the settings page against Settings' defaults, and every link to a file that exists

#include "core/Settings.hpp"
#include "ui/Keymap.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

const fs::path userDocs = fs::path(CM_DOCS) / "user";

std::string readText(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

/** The code spans in a piece of Markdown: `x`, and ``x` `` for text with a backtick in it */
std::vector<std::string> codeSpans(const std::string& text)
{
    std::vector<std::string> out;
    std::size_t i = 0;
    while ((i = text.find('`', i)) != std::string::npos) {
        std::size_t ticks = 0;
        while (i + ticks < text.size() && text[i + ticks] == '`')
            ++ticks;
        const std::string fence(ticks, '`');
        std::size_t end = text.find(fence, i + ticks);
        // A closing run must be exactly as long
        while (end != std::string::npos && end + ticks < text.size() && text[end + ticks] == '`')
            end = text.find(fence, end + ticks + 1);
        if (end == std::string::npos)
            break;
        std::string span = text.substr(i + ticks, end - i - ticks);
        if (span.size() > 2 && span.front() == ' ' && span.back() == ' ')
            span = span.substr(1, span.size() - 2);
        out.push_back(span);
        i = end + ticks;
    }
    return out;
}

std::vector<std::string> cells(const std::string& row)
{
    std::vector<std::string> out;
    std::stringstream in(row.substr(1));
    std::string cell;
    while (std::getline(in, cell, '|'))
        out.push_back(cell);
    return out;
}

} // namespace

TEST_CASE("the keymap page lists every default shortcut, and only those")
{
    const std::string page = readText(userDocs / "keymap.md");
    REQUIRE(!page.empty());
#ifdef __APPLE__
    const std::size_t column = 2; // Command | Windows and Linux | macOS | Id
#else
    const std::size_t column = 1;
#endif
    std::map<std::string, std::set<std::string>> documented;
    std::istringstream lines(page);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind("| ", 0) != 0)
            continue;
        const auto row = cells(line);
        if (row.size() < 4)
            continue;
        const auto id = codeSpans(row[3]);
        if (id.size() != 1)
            continue; // the header
        INFO("keymap.md: " << line);
        CHECK(documented.count(id[0]) == 0); // each command once
        for (const std::string& chord : codeSpans(row[column]))
            documented[id[0]].insert(chord);
        documented[id[0]]; // a command listed with "—" here
    }

    std::map<std::string, std::set<std::string>> actual;
    const cm::Keymap keymap = cm::Keymap::defaults(); // kept: a temporary's bindings() would dangle in the loop
    for (const cm::Keymap::Binding& b : keymap.bindings())
        actual[b.command].insert(b.chord.text());
    for (const auto& [command, chords] : actual) {
        INFO("the default shortcuts of " << command << " (docs/user/keymap.md)");
        REQUIRE(documented.count(command) == 1);
        CHECK(documented[command] == chords);
    }
    for (const auto& [command, chords] : documented) {
        INFO(command << " is in docs/user/keymap.md");
        if (!chords.empty())
            CHECK(actual.count(command) == 1);
    }
}

TEST_CASE("the settings page names every top-level setting")
{
    const std::string page = readText(userDocs / "settings.md");
    REQUIRE(!page.empty());
    const nlohmann::json defaults = cm::parseJsonc(cm::Settings::defaultsText());
    REQUIRE(defaults.is_object());
    const auto spans = codeSpans(page);
    const std::set<std::string> named(spans.begin(), spans.end());
    for (const auto& [key, value] : defaults.items()) {
        if (value.is_object() && !value.empty()) {
            for (const auto& [sub, ignored] : value.items()) {
                INFO("docs/user/settings.md names " << key << "." << sub);
                CHECK(named.count(key + "." + sub) == 1);
            }
        } else {
            INFO("docs/user/settings.md names " << key);
            CHECK(named.count(key) == 1);
        }
    }
}

TEST_CASE("the user docs link to files that exist")
{
    const std::regex link(R"(\]\(([^)#\s]+)(#[^)]*)?\))");
    std::vector<fs::path> pages;
    for (const auto& entry : fs::directory_iterator(userDocs))
        if (entry.path().extension() == ".md")
            pages.push_back(entry.path());
    pages.push_back(fs::path(CM_DOCS).parent_path() / "README.md");
    CHECK(pages.size() >= 5);
    for (const fs::path& page : pages) {
        const std::string text = readText(page);
        for (std::sregex_iterator it(text.begin(), text.end(), link), end; it != end; ++it) {
            const std::string target = (*it)[1];
            if (target.find("://") != std::string::npos || target.rfind("mailto:", 0) == 0)
                continue;
            INFO(page.filename().string() << " links to " << target);
            CHECK(fs::exists(page.parent_path() / target));
        }
    }
}
