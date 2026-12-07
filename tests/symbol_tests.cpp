#include "TempDir.hpp"

#include "ext/Packs.hpp"
#include "project/Session.hpp"
#include "syntax/SymbolIndex.hpp"
#include "syntax/Syntax.hpp"

#include <doctest/doctest.h>

#include <fstream>
#include <thread>

using namespace cm;
namespace fs = std::filesystem;

namespace {

const char* const source = "#define LIMIT 4\n"
                           "namespace app {\n"
                           "class Widget {\n"
                           "public:\n"
                           "    void draw();\n"
                           "    int width = 0;\n"
                           "};\n"
                           "struct Point { int x, y; };\n"
                           "void Widget::draw() { }\n"
                           "}\n"
                           "int main() { return 0; }\n";

void write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

} // namespace

TEST_CASE("symbols from a file's outline")
{
    auto syntax = Syntax::create(packRegistry().language("cpp")->spec);
    REQUIRE(syntax);
    const auto symbols = symbolsOf(source, *syntax, "src/app.cpp");
    std::vector<std::string> seen;
    for (const Symbol& s : symbols)
        seen.push_back(s.kind + ":" + (s.container.empty() ? "" : s.container + "::") + s.name + "@" + std::to_string(s.line));
    const std::vector<std::string> expected = {"macro:LIMIT@0",          "namespace:app@1",         "class:app::Widget@2",
                                               "function:app::Widget::draw@4", "field:app::Widget::width@5",
                                               "struct:app::Point@7",    "field:app::Point::x@7",   "field:app::Point::y@7",
                                               "function:app::Widget::draw@8", "function:main@10"};
    CHECK(seen == expected);
    CHECK(symbols[2].file == "src/app.cpp");
    CHECK(std::string(source).substr(symbols[2].offset, 6) == "Widget");
    CHECK(isClassKind("struct"));
    CHECK_FALSE(isClassKind("function"));
}

TEST_CASE("searching symbols")
{
    auto syntax = Syntax::create(packRegistry().language("cpp")->spec);
    REQUIRE(syntax);
    SymbolIndex index;
    std::map<std::string, SymbolIndex::FileEntry> files;
    files["src/app.cpp"].symbols = symbolsOf(source, *syntax, "src/app.cpp");
    files["src/wide.cpp"].symbols = symbolsOf("class WidgetFactory {};\nint widen();\n", *syntax, "src/wide.cpp");
    index.set(std::move(files));
    CHECK(index.size() == 12);

    // Exact first, then the names it starts, then the rest; classes only for Go to Class
    auto found = index.search("widget", true);
    REQUIRE(found.size() == 2);
    CHECK(found[0].symbol->name == "Widget");
    CHECK(found[1].symbol->name == "WidgetFactory");
    CHECK(found[0].positions == std::vector<int>{0, 1, 2, 3, 4, 5});
    found = index.search("wid", false);
    REQUIRE(found.size() >= 4);
    CHECK(found[0].symbol->name == "Widget");
    // A container narrows it
    found = index.search("Widget::dr", false);
    REQUIRE(!found.empty());
    CHECK(found[0].symbol->name == "draw");
    CHECK(found[0].symbol->container == "app::Widget");
    found = index.search("Point.x", false);
    REQUIRE(found.size() == 1);
    CHECK(found[0].symbol->kind == "field");
    CHECK(index.search("  ", false).empty());
    CHECK(index.search("main", true).empty());
}

TEST_CASE("building the index from files")
{
    TempDir dir;
    const fs::path root = dir.path;
    write(root / "src/a.cpp", "class Alpha {};\n");
    write(root / "src/b.h", "struct Beta {};\n");
    write(root / "notes.txt", "class NotCode {};\n");
    auto syntax = Syntax::create(packRegistry().language("cpp")->spec);
    REQUIRE(syntax);
    auto syntaxFor = [&](const fs::path& path) -> Syntax* {
        const LanguageDef* def = packRegistry().forFile(path);
        return def && def->id == "cpp" ? syntax.get() : nullptr;
    };
    const std::vector<std::string> list = {"src/a.cpp", "src/b.h", "notes.txt"};
    auto built = SymbolIndex::build(root, list, {}, syntaxFor);
    REQUIRE(built.size() == 2);
    CHECK(built["src/a.cpp"].symbols.at(0).name == "Alpha");
    CHECK(built["src/b.h"].symbols.at(0).kind == "struct");
    // Unchanged files keep what was found; a changed one is read again
    built["src/a.cpp"].symbols[0].name = "Kept";
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    write(root / "src/b.h", "struct Gamma {};\n");
    auto again = SymbolIndex::build(root, list, built, syntaxFor);
    CHECK(again["src/a.cpp"].symbols.at(0).name == "Kept");
    CHECK(again["src/b.h"].symbols.at(0).name == "Gamma");
    // Stopped early
    CHECK(SymbolIndex::build(root, list, {}, syntaxFor, [] { return true; }).empty());
}

TEST_CASE("the session keeps recent locations and git answers")
{
    Session session;
    session.recentLocations = nlohmann::json::array({{{"path", "src/a.cpp"}, {"line", 4}, {"changed", true}}});
    session.gitAllowedCommands = {"one", "two"};
    const Session back = Session::fromJson(session.toJson());
    REQUIRE(back.recentLocations.size() == 1);
    CHECK(back.recentLocations[0]["line"] == 4);
    CHECK(back.gitAllowedCommands == std::vector<std::string>{"one", "two"});
    // An answer saved before there could be several
    nlohmann::json old = session.toJson();
    old["gitAllowedCommands"] = "single";
    CHECK(Session::fromJson(old).gitAllowedCommands == std::vector<std::string>{"single"});
}
