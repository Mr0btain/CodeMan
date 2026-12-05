#include "core/TextBuffer.hpp"
#include "syntax/Syntax.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string kindAt(const cm::Syntax& syntax, const cm::TextBuffer& buffer, std::size_t offset)
{
    std::string found;
    for (const cm::HighlightSpan& span : syntax.highlights(buffer, 0, buffer.length()))
        if (span.start <= offset && offset < span.end)
            found = syntax.kinds()[span.kind];
    return found;
}

} // namespace

TEST_CASE("the C++ highlights query compiles and colors tokens")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    cm::TextBuffer buffer("// note\nint main() { return 42; }\n");
    syntax->parse(buffer);
    REQUIRE(syntax->hasTree());
    CHECK(kindAt(*syntax, buffer, 0) == "comment");
    CHECK(kindAt(*syntax, buffer, 8).rfind("type", 0) == 0);      // int
    CHECK(kindAt(*syntax, buffer, 12).rfind("function", 0) == 0); // main
    CHECK(kindAt(*syntax, buffer, 21).rfind("keyword", 0) == 0);  // return
    CHECK(kindAt(*syntax, buffer, 28) == "number");               // 42
}

TEST_CASE("incremental edits keep the tree in step with the text")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    cm::TextBuffer buffer("int x = 1;\n");
    syntax->parse(buffer);

    // Turn the line into a comment
    const auto edit = cm::describeEdit(buffer, 0, 0, "// ");
    buffer.insert(0, "// ");
    syntax->edit(edit, buffer);
    CHECK(kindAt(*syntax, buffer, 5) == "comment");

    // And back
    const auto undo = cm::describeEdit(buffer, 0, 3, "");
    buffer.erase(0, 3);
    syntax->edit(undo, buffer);
    CHECK(kindAt(*syntax, buffer, 8) == "number");
}

TEST_CASE("background parsing catches up with edits made while it runs")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    std::string source;
    for (int i = 0; i < 20000; ++i)
        source += "int value" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
    cm::TextBuffer buffer(source);

    // A stand-in for the UI thread's task queue
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
    int updates = 0;
    syntax->startBackground(
        buffer, [&](std::function<void()> task) { std::lock_guard lock(mutex); tasks.push_back(std::move(task)); },
        [&] { ++updates; });
    CHECK(syntax->parsing());

    // Edits while the first parse runs: comment out the first line
    const auto edit = cm::describeEdit(buffer, 0, 0, "// ");
    buffer.insert(0, "// ");
    syntax->edit(edit, buffer);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (syntax->parsing() && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard lock(mutex);
            run.swap(tasks);
        }
        for (auto& task : run)
            task();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(syntax->parsing());
    CHECK(updates >= 1);
    CHECK(kindAt(*syntax, buffer, 5) == "comment");
    CHECK(kindAt(*syntax, buffer, buffer.lineStart(1)).rfind("type", 0) == 0);
}

TEST_CASE("predicates skip huge captures instead of running a regex over them")
{
    auto syntax = cm::Syntax::create(cm::cppLanguage());
    REQUIRE(syntax);
    // One identifier of 2 MB: C's query checks identifiers with #match? (constants are all caps)
    const std::string name(2'000'000, 'A');
    cm::TextBuffer buffer("int " + name + " = 1;\n");
    syntax->parse(buffer);
    CHECK_FALSE(syntax->highlights(buffer, 0, buffer.length()).empty());
    CHECK(kindAt(*syntax, buffer, 0).rfind("type", 0) == 0);
}
