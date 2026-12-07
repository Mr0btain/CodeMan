#include "TempDir.hpp"
#include "core/Process.hpp"
#include "core/Processes.hpp"
#include "core/Socket.hpp"
#include "dap/DapClient.hpp"
#include "dap/Debugger.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using Json = nlohmann::json;

TEST_CASE("breakpoints: toggling, order, and the session file")
{
    cm::Breakpoints b;
    CHECK(b.toggle("/p/b.cpp", 4));
    CHECK(b.toggle("/p/a.cpp", 9));
    CHECK(b.toggle("/p/a.cpp", 2));
    CHECK_FALSE(b.toggle("/p/b.cpp", 4)); // off again
    REQUIRE(b.all().size() == 2);
    CHECK(b.all()[0].line == 2);
    CHECK(b.all()[1].line == 9);
    CHECK(b.files() == std::vector<fs::path>{"/p/a.cpp"});
    b.add({.file = "/elsewhere/c.cpp", .line = 0, .enabled = false});

    const Json json = b.toJson("/p");
    CHECK(json["lines"][0]["file"] == "/elsewhere/c.cpp");
    CHECK(json["lines"][1]["file"] == "a.cpp");
    const cm::Breakpoints back = cm::Breakpoints::fromJson(json, "/p");
    REQUIRE(back.all().size() == 3);
    CHECK(back.find("/p/a.cpp", 9));
    CHECK_FALSE(back.find("/elsewhere/c.cpp", 0)->enabled);
    CHECK(cm::Breakpoints::fromJson(Json::object(), "/p").all().empty());
}

TEST_CASE("breakpoints move with their lines")
{
    cm::Breakpoints b;
    b.add({.file = "/p/a.cpp", .line = 3});
    b.add({.file = "/p/a.cpp", .line = 10});
    b.add({.file = "/p/other.cpp", .line = 10});

    // Two lines typed above: both move down; another file's stay
    CHECK(b.textChanged("/p/a.cpp", 1, 4, 0, 2));
    CHECK(b.find("/p/a.cpp", 5));
    CHECK(b.find("/p/a.cpp", 12));
    CHECK(b.find("/p/other.cpp", 10));

    // Enter at the start of line 5 pushes its breakpoint down; in the middle of it, it stays
    CHECK(b.textChanged("/p/a.cpp", 5, 0, 0, 1));
    CHECK(b.find("/p/a.cpp", 6));
    CHECK(b.textChanged("/p/a.cpp", 6, 3, 0, 1));
    CHECK(b.find("/p/a.cpp", 6));
    CHECK(b.find("/p/a.cpp", 14));

    // Lines 7 to 14 joined into line 6: the breakpoint on 14 goes with its line
    CHECK(b.textChanged("/p/a.cpp", 6, 2, 8, 0));
    CHECK(b.in("/p/a.cpp").size() == 1);
    CHECK_FALSE(b.textChanged("/p/a.cpp", 0, 0, 0, 0));

    b.setVerified("/p/a.cpp", {{true, ""}});
    CHECK(b.find("/p/a.cpp", 6)->verified);
    b.clearVerified();
    CHECK_FALSE(b.find("/p/a.cpp", 6)->verified);
}

TEST_CASE("breakpoints: conditions, logpoints, functions and exceptions")
{
    cm::Breakpoints b;
    b.add({.file = "/p/a.cpp", .line = 4, .condition = "i == 3", .hitCondition = "2"});
    b.add({.file = "/p/a.cpp", .line = 9, .logMessage = "i is {i}"});
    CHECK(b.find("/p/a.cpp", 4)->conditional());
    CHECK(b.find("/p/a.cpp", 9)->logpoint());
    CHECK_FALSE(b.find("/p/a.cpp", 9)->conditional());
    // Adding on a line that has one replaces it
    b.add({.file = "/p/a.cpp", .line = 9, .logMessage = "i = {i}"});
    REQUIRE(b.in("/p/a.cpp").size() == 2);
    CHECK(b.find("/p/a.cpp", 9)->logMessage == "i = {i}");
    CHECK(b.setEnabled("/p/a.cpp", 9, false));
    CHECK_FALSE(b.setEnabled("/p/a.cpp", 5, false));

    // The second hit: gdb lets one go by, lldb-dap ignores one fewer than it's told
    using Kind = cm::DebugAdapter::Kind;
    CHECK(cm::breakpointArguments(*b.find("/p/a.cpp", 4), Kind::Gdb) == Json{{"line", 5}, {"condition", "i == 3"}, {"hitCondition", "1"}});
    CHECK(cm::breakpointArguments(*b.find("/p/a.cpp", 4), Kind::LldbDap)["hitCondition"] == "2");
    CHECK(cm::breakpointArguments(*b.find("/p/a.cpp", 9), Kind::Gdb) == Json{{"line", 10}, {"logMessage", "i = {i}"}});
    // The first hit is every hit
    CHECK_FALSE(cm::breakpointArguments(cm::LineBreakpoint{.hitCondition = "1"}, Kind::Gdb).contains("hitCondition"));

    b.addFunction({.name = "area"});
    b.addFunction({.name = "Shape::draw", .condition = "n > 1"});
    b.addFunction({.name = "area", .hitCondition = "3"}); // replaces
    REQUIRE(b.functions().size() == 2);
    CHECK(b.findFunction("area")->hitCondition == "3");
    CHECK(cm::breakpointArguments(b.functions()[1], Kind::Gdb) == Json{{"name", "Shape::draw"}, {"condition", "n > 1"}});
    CHECK(b.setFunctionEnabled("area", false));
    b.setFunctionsVerified({{true, ""}}); // only the enabled one was sent
    CHECK(b.findFunction("Shape::draw")->verified);
    CHECK_FALSE(b.findFunction("area")->verified);
    b.setExceptions(true, false);

    // The session file keeps all of it
    const cm::Breakpoints back = cm::Breakpoints::fromJson(b.toJson("/p"), "/p");
    REQUIRE(back.all().size() == 2);
    CHECK(back.find("/p/a.cpp", 4)->condition == "i == 3");
    CHECK(back.find("/p/a.cpp", 4)->hitCondition == "2");
    CHECK(back.find("/p/a.cpp", 9)->logMessage == "i = {i}");
    CHECK_FALSE(back.find("/p/a.cpp", 9)->enabled);
    REQUIRE(back.functions().size() == 2);
    CHECK_FALSE(back.findFunction("area")->enabled);
    CHECK(back.functions()[1].condition == "n > 1");
    CHECK(back.exceptionsThrown());
    CHECK_FALSE(back.exceptionsCaught());
    // And reads the plain list that came before
    CHECK(cm::Breakpoints::fromJson(Json::array({{{"file", "a.cpp"}, {"line", 2}}}), "/p").find("/p/a.cpp", 2));

    // Remove All leaves the exceptions
    b.clear();
    CHECK_FALSE(b.any());
    CHECK(b.exceptionsThrown());
    b.removeFunction("nothing");

    CHECK(cm::validHitCondition("3"));
    CHECK_FALSE(cm::validHitCondition("0"));
    CHECK_FALSE(cm::validHitCondition("> 3"));
    CHECK_FALSE(cm::validHitCondition(""));

    // Exception filters: the adapter's own names
    const Json gdb = Json::parse(R"([{"filter":"assert"},{"filter":"throw"},{"filter":"rethrow"},{"filter":"catch"}])");
    CHECK(cm::exceptionFilters(gdb, true, false) == std::vector<std::string>{"throw", "rethrow"});
    CHECK(cm::exceptionFilters(gdb, false, true) == std::vector<std::string>{"catch"});
    CHECK(cm::exceptionFilters(gdb, false, false).empty());
    const Json lldb = Json::parse(R"([{"filter":"cpp_catch"},{"filter":"cpp_throw"},{"filter":"objc_throw"}])");
    CHECK(cm::exceptionFilters(lldb, true, true) == std::vector<std::string>{"cpp_catch", "cpp_throw"});
}

TEST_CASE("the expression under the mouse")
{
    const std::string line = "    total += p->next.x * count; // x here";
    std::size_t start = 0;
    CHECK(cm::expressionAt(line, line.find("total") + 2, &start) == "total");
    CHECK(start == 4);
    CHECK(cm::expressionAt(line, line.find(".x") + 1) == "p->next.x");
    CHECK(cm::expressionAt(line, line.find("next") + 1) == "p->next");
    CHECK(cm::expressionAt(line, line.find("p->")) == "p");
    CHECK(cm::expressionAt(line, line.find("count") + 5) == "count"); // just after the name
    CHECK(cm::expressionAt(line, line.find("+=")).empty());
    CHECK(cm::expressionAt(line, line.rfind("x")).empty()); // in a comment
    CHECK(cm::expressionAt("f(\"name\")", 4).empty()); // in a string
    CHECK(cm::expressionAt("a = 42;", 5).empty()); // a number
    CHECK(cm::expressionAt("f().x", 4) == "x"); // a call isn't evaluated
    CHECK(cm::expressionAt("a . b", 4) == "a.b");
    CHECK(cm::expressionAt("", 0).empty());
    CHECK(cm::expressionAt("ab", 9).empty());
}

TEST_CASE("values at the ends of lines")
{
    const std::vector<std::string> lines = {
        "int helper() { return 1; }",
        "int area(const Point& p) {",
        "    int a = p.x * p.y; // a, p",
        "    std::string s = \"a\";",
        "    other.a = a + a;",
        "    return a;",
    };
    const std::vector<std::pair<std::string, std::string>> values = {
        {"p", "{x = 3, y = 4}"}, {"a", "12"}, {"s", std::string(80, 'z')}};
    const auto shown = cm::inlineValues(lines, 10, values);
    // From the function's own first line: helper() above is left alone
    REQUIRE(shown.size() == 5);
    CHECK(shown[0] == std::pair<int, std::string>{11, "p = {x = 3, y = 4}"});
    CHECK(shown[1] == std::pair<int, std::string>{12, "a = 12, p = {x = 3, y = 4}"}); // in order; x isn't p's x
    CHECK(shown[2].first == 13);
    CHECK(shown[2].second.size() < 70); // cut short
    CHECK(shown[2].second.find("a = ") == std::string::npos); // "a" in a string
    CHECK(shown[3] == std::pair<int, std::string>{14, "a = 12"}); // other.a is a member
    CHECK(shown[4] == std::pair<int, std::string>{15, "a = 12"});
    CHECK(cm::inlineValues(lines, 0, {}).empty());
}

TEST_CASE("debug adapters and launching")
{
    using Kind = cm::DebugAdapter::Kind;
    CHECK(cm::adapterKindOf("/usr/bin/gdb") == Kind::Gdb);
    CHECK(cm::adapterKindOf("/usr/bin/lldb-dap-19") == Kind::LldbDap);
    CHECK(cm::adapterKindOf("C:\\LLVM\\bin\\lldb-vscode.exe") == Kind::LldbDap);
    CHECK(cm::adapterCommand(Kind::Gdb, "gdb") == std::vector<std::string>{"gdb", "-q", "-i=dap"});
    CHECK(cm::adapterCommand(Kind::LldbDap, "lldb-dap") == std::vector<std::string>{"lldb-dap"});
    CHECK_FALSE(cm::findDebugAdapter("", "/no/such/debugger", cm::DebugToolchain::Gcc));

    const Json gdb = cm::launchArguments(Kind::Gdb, "/p/demo", {"a b"}, "/p", {{"X", "1"}});
    CHECK(gdb["program"] == "/p/demo");
    CHECK(gdb["args"] == Json{"a b"});
    CHECK(gdb["env"] == Json{{"X", "1"}});
    CHECK(gdb["stopAtBeginningOfMainSubprogram"] == false);
    const Json lldb = cm::launchArguments(Kind::LldbDap, "/p/demo", {}, "/p", {{"X", "1"}});
    CHECK(lldb["env"] == Json{"X=1"});
    CHECK(lldb["stopOnEntry"] == false);

    const Json attachGdb = cm::attachArguments(Kind::Gdb, 42, "/p/demo");
    CHECK(attachGdb["pid"] == 42);
    CHECK(attachGdb["program"] == "/p/demo");
    CHECK_FALSE(attachGdb.contains("stopOnEntry"));
    const Json attachLldb = cm::attachArguments(Kind::LldbDap, 42, {});
    CHECK_FALSE(attachLldb.contains("program"));
    CHECK(attachLldb["stopOnEntry"] == false);

    // CodeLLDB: its environment is an object, its output goes to the console, and its hit count is a comparison
    CHECK(cm::adapterKindOf("/x/extension/adapter/codelldb") == Kind::CodeLldb);
    CHECK(cm::adapterKindOf("C:\\x\\codelldb.exe") == Kind::CodeLldb);
    CHECK(cm::adapterId(Kind::CodeLldb) == "codelldb");
    CHECK(cm::adapterCommand(Kind::CodeLldb, "/no/such/codelldb") == std::vector<std::string>{"/no/such/codelldb"});
    const Json code = cm::launchArguments(Kind::CodeLldb, "/p/demo", {}, "/p", {{"X", "1"}});
    CHECK(code["env"] == Json{{"X", "1"}});
    CHECK(code["console"] == "internalConsole");
    CHECK(code["stopOnEntry"] == false);
    CHECK(cm::attachArguments(Kind::CodeLldb, 7, {})["stopOnEntry"] == false);
    cm::LineBreakpoint b{.file = "/p/a.cpp", .line = 2, .hitCondition = "3"};
    CHECK(cm::breakpointArguments(b, Kind::CodeLldb)["hitCondition"] == ">= 3");
    CHECK(cm::breakpointArguments(b, Kind::LldbDap)["hitCondition"] == "3");
    CHECK(cm::breakpointArguments(b, Kind::Gdb)["hitCondition"] == "2");

    CHECK(cm::gdbLocation("/p/main.cpp", 6) == "-source \"/p/main.cpp\" -line 7");
    CHECK(cm::gdbLocation("/my \"p\"/a b.cpp", 0) == "-source \"/my \\\"p\\\"/a b.cpp\" -line 1");
}

TEST_CASE("the debugger for each toolchain")
{
    using Kind = cm::DebugAdapter::Kind;
    using Order = std::vector<Kind>;
    // gdb can't read MSVC's PDBs, and doesn't run on macOS: LLDB there
    CHECK(cm::adapterOrder(cm::DebugToolchain::Msvc, false) == Order{Kind::LldbDap, Kind::CodeLldb});
    CHECK(cm::adapterOrder(cm::DebugToolchain::Gcc, true) == Order{Kind::LldbDap, Kind::CodeLldb});
    CHECK(cm::adapterOrder(cm::DebugToolchain::Clang, false) == Order{Kind::LldbDap, Kind::CodeLldb, Kind::Gdb});
    CHECK(cm::adapterOrder(cm::DebugToolchain::Gcc, false) == Order{Kind::Gdb, Kind::LldbDap, Kind::CodeLldb});

    // A downloaded CodeLLDB is used when nothing else is asked for and found
    TempDir dir;
    const fs::path codelldb = dir.write("extension/adapter/codelldb", "");
    const std::optional<cm::DebugAdapter> asked = cm::findDebugAdapter("codelldb", "", cm::DebugToolchain::Gcc, codelldb.string());
    REQUIRE(asked);
    CHECK(asked->kind == Kind::CodeLldb);
    CHECK_FALSE(cm::findDebugAdapter("codelldb", "", cm::DebugToolchain::Gcc, (dir.path / "gone").string()));
    // MSVC never gets gdb, even when it's all there is: CodeLLDB, if downloaded, or nothing
    const std::optional<cm::DebugAdapter> msvc = cm::findDebugAdapter("", "", cm::DebugToolchain::Msvc, codelldb.string());
    REQUIRE(msvc);
    CHECK(msvc->kind != Kind::Gdb);
    // debugger.path wins, and its name says its kind
    const std::optional<cm::DebugAdapter> path = cm::findDebugAdapter("gdb", codelldb.string(), cm::DebugToolchain::Gcc);
    REQUIRE(path);
    CHECK(path->kind == Kind::CodeLldb);
}

TEST_CASE("the processes to attach to")
{
    const std::vector<cm::ProcessInfo> processes = cm::runningProcesses();
#ifdef __linux__
    // At least the test runner's parent; never the runner itself
    CHECK_FALSE(processes.empty());
#endif
    for (const cm::ProcessInfo& p : processes) {
        CHECK(p.pid > 0);
        CHECK_FALSE(p.command.empty());
    }
    CHECK(std::is_sorted(processes.begin(), processes.end(),
                         [](const cm::ProcessInfo& a, const cm::ProcessInfo& b) { return a.pid > b.pid; }));
}

namespace {

/** Events and answers from the reader thread, waited for in order */
struct Inbox {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::pair<std::string, Json>> events;
    bool exited = false;

    void add(const std::string& name, const Json& body)
    {
        std::lock_guard lock(mutex);
        events.emplace_back(name, body);
        changed.notify_all();
    }
    /** The first [name] after [from], waiting up to 20 s; its index, or -1 */
    int wait(const std::string& name, std::size_t from = 0)
    {
        std::unique_lock lock(mutex);
        int found = -1;
        changed.wait_for(lock, std::chrono::seconds(20), [&] {
            for (std::size_t i = from; i < events.size(); ++i)
                if (events[i].first == name) {
                    found = int(i);
                    return true;
                }
            return exited;
        });
        return found;
    }
    Json body(int index)
    {
        std::lock_guard lock(mutex);
        return events[std::size_t(index)].second;
    }
};

} // namespace

TEST_CASE("a debug session with gdb")
{
    const std::optional<cm::DebugAdapter> gdb = cm::findDebugAdapter("gdb", "", cm::DebugToolchain::Gcc);
    if (!gdb || cm::findOnPath("c++").empty()) {
        MESSAGE("gdb or c++ isn't installed: skipped");
        return;
    }
    TempDir dir;
    const fs::path source = dir.write("main.cpp", "#include <cstdio>\n"
                                                  "int twice(int n) {\n"
                                                  "    int r = n * 2;\n"
                                                  "    return r;\n"
                                                  "}\n"
                                                  "int main() {\n"
                                                  "    int x = twice(21);\n"
                                                  "    std::printf(\"x=%d\\n\", x);\n"
                                                  "    return 3;\n"
                                                  "}\n");
    const fs::path program = dir.path / "demo";
    auto compiler = cm::Process::start({"c++", "-g", "-O0", source.string(), "-o", program.string()}, dir.path.string(), true);
    REQUIRE(compiler);
    char sink[4096];
    while (compiler->read(sink, sizeof sink)) {
    }
    REQUIRE(compiler->wait() == 0);

    Inbox inbox;
    cm::DapClient::Options options;
    options.command = gdb->command;
    options.workingDir = dir.path.string();
    options.onEvent = [&](const std::string& name, const Json& body) { inbox.add(name, body); };
    options.onExit = [&](bool) {
        std::lock_guard lock(inbox.mutex);
        inbox.exited = true;
        inbox.changed.notify_all();
    };
    auto client = cm::DapClient::start(options);
    REQUIRE(client);
    // Answers come in as events named after the command, to wait for them the same way
    auto ask = [&](const std::string& command, Json args) {
        client->request(command, std::move(args), [&, command](const Json& body) { inbox.add("<" + command, body); },
                        [&, command](const std::string& why) { inbox.add("!" + command, {{"why", why}}); });
    };

    ask("initialize", cm::DapClient::initializeArguments("gdb"));
    REQUIRE(inbox.wait("<initialize") >= 0);
    CHECK(inbox.body(inbox.wait("<initialize")).value("supportsConfigurationDoneRequest", false));
    ask("launch", cm::launchArguments(gdb->kind, program, {}, dir.path, {}));
    REQUIRE(inbox.wait("initialized") >= 0);
    ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", {{{"line", 3}}}}});
    REQUIRE(inbox.wait("<setBreakpoints") >= 0);
    ask("configurationDone", Json::object());

    const int stop = inbox.wait("stopped");
    REQUIRE(stop >= 0);
    CHECK(inbox.body(stop)["reason"] == "breakpoint");
    const int thread = inbox.body(stop).value("threadId", 1);
    ask("stackTrace", {{"threadId", thread}});
    const int trace = inbox.wait("<stackTrace");
    REQUIRE(trace >= 0);
    const Json frames = inbox.body(trace)["stackFrames"];
    REQUIRE(frames.size() >= 2);
    CHECK(frames[0]["name"] == "twice");
    CHECK(frames[0]["line"] == 3);
    CHECK(frames[1]["name"] == "main");

    ask("evaluate", {{"expression", "n + 1"}, {"frameId", frames[0]["id"]}, {"context", "watch"}});
    const int value = inbox.wait("<evaluate");
    REQUIRE(value >= 0);
    CHECK(inbox.body(value)["result"] == "22");
    // A failed request says why
    ask("evaluate", {{"expression", "no_such_name"}, {"frameId", frames[0]["id"]}, {"context", "watch"}});
    CHECK(inbox.wait("!evaluate") >= 0);

    ask("continue", {{"threadId", thread}});
    const int exited = inbox.wait("exited", std::size_t(stop));
    REQUIRE(exited >= 0);
    CHECK(inbox.body(exited)["exitCode"] == 3);
    CHECK(inbox.wait("terminated") >= 0);
    ask("disconnect", Json::object());
    inbox.wait("<disconnect");
    client.reset();
}

TEST_CASE("breakpoint kinds with gdb")
{
    const std::optional<cm::DebugAdapter> gdb = cm::findDebugAdapter("gdb", "", cm::DebugToolchain::Gcc);
    if (!gdb || cm::findOnPath("c++").empty()) {
        MESSAGE("gdb or c++ isn't installed: skipped");
        return;
    }
    TempDir dir;
    const fs::path source = dir.write("main.cpp", "#include <stdexcept>\n"
                                                  "int twice(int n) {\n"
                                                  "    int r = n * 2;\n"
                                                  "    return r;\n"
                                                  "}\n"
                                                  "void boom(int i) {\n"
                                                  "    if (i == 2) throw std::runtime_error(\"two\");\n"
                                                  "}\n"
                                                  "int main() {\n"
                                                  "    int sum = 0;\n"
                                                  "    for (int i = 0; i < 5; ++i)\n"
                                                  "        sum += twice(i);\n"
                                                  "    try { for (int i = 0; i < 3; ++i) boom(i); } catch (...) {}\n"
                                                  "    return sum;\n"
                                                  "}\n");
    const fs::path program = dir.path / "demo";
    auto compiler = cm::Process::start({"c++", "-g", "-O0", source.string(), "-o", program.string()}, dir.path.string(), true);
    REQUIRE(compiler);
    char sink[4096];
    while (compiler->read(sink, sizeof sink)) {
    }
    REQUIRE(compiler->wait() == 0);

    Inbox inbox;
    cm::DapClient::Options options;
    options.command = gdb->command;
    options.workingDir = dir.path.string();
    options.onEvent = [&](const std::string& name, const Json& body) { inbox.add(name, body); };
    options.onExit = [&](bool) {
        std::lock_guard lock(inbox.mutex);
        inbox.exited = true;
        inbox.changed.notify_all();
    };
    auto client = cm::DapClient::start(options);
    REQUIRE(client);
    auto ask = [&](const std::string& command, Json args) {
        client->request(command, std::move(args), [&, command](const Json& body) { inbox.add("<" + command, body); },
                        [&, command](const std::string& why) { inbox.add("!" + command, {{"why", why}}); });
    };

    ask("initialize", cm::DapClient::initializeArguments("gdb"));
    const int init = inbox.wait("<initialize");
    REQUIRE(init >= 0);
    const Json capabilities = inbox.body(init);
    CHECK(capabilities.value("supportsLogPoints", false));
    CHECK(capabilities.value("supportsHitConditionalBreakpoints", false));
    CHECK(capabilities.value("supportsFunctionBreakpoints", false));
    const std::vector<std::string> filters =
        cm::exceptionFilters(capabilities.value("exceptionBreakpointFilters", Json::array()), true, false);
    CHECK(std::find(filters.begin(), filters.end(), "throw") != filters.end());

    ask("launch", cm::launchArguments(gdb->kind, program, {}, dir.path, {}));
    REQUIRE(inbox.wait("initialized") >= 0);
    // A logpoint in twice(); a breakpoint in the loop from its third hit; boom() when i is 1; C++ throws
    cm::Breakpoints b;
    b.add({.file = source, .line = 2, .logMessage = "twice n={n}"});
    b.add({.file = source, .line = 11, .hitCondition = "3"});
    b.addFunction({.name = "boom", .condition = "i == 1"});
    Json lines = Json::array();
    for (const cm::LineBreakpoint* line : b.in(source))
        lines.push_back(cm::breakpointArguments(*line, gdb->kind));
    ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", lines}});
    ask("setFunctionBreakpoints", {{"breakpoints", Json::array({cm::breakpointArguments(b.functions()[0], gdb->kind)})}});
    ask("setExceptionBreakpoints", {{"filters", filters}});
    REQUIRE(inbox.wait("<setExceptionBreakpoints") >= 0);
    ask("configurationDone", Json::object());

    auto stopLine = [&](int stop) {
        const int thread = inbox.body(stop).value("threadId", 1);
        ask("stackTrace", {{"threadId", thread}, {"levels", 5}});
        const int trace = inbox.wait("<stackTrace", std::size_t(stop));
        REQUIRE(trace >= 0);
        // The first frame with a source, as Debugs chooses
        const Json frames = inbox.body(trace)["stackFrames"];
        for (const Json& f : frames)
            if (f.contains("source"))
                return f.value("line", 0);
        return 0;
    };
    // The third time round the loop: two logpoint lines came first, and gdb didn't stop for them
    int stop = inbox.wait("stopped");
    REQUIRE(stop >= 0);
    CHECK(stopLine(stop) == 12);
    int logged = 0;
    {
        std::lock_guard lock(inbox.mutex);
        for (std::size_t i = 0; i < std::size_t(stop); ++i)
            if (inbox.events[i].first == "output" && inbox.events[i].second.value("output", "").rfind("twice n=", 0) == 0)
                ++logged;
    }
    CHECK(logged == 2);
    // The loop's breakpoint goes; boom(1) stops, then the throw in boom(2)
    ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", Json::array()}});
    inbox.wait("<setBreakpoints", std::size_t(stop));
    ask("continue", {{"threadId", 1}});
    stop = inbox.wait("stopped", std::size_t(stop) + 1);
    REQUIRE(stop >= 0);
    CHECK(stopLine(stop) == 7);
    const Json hit = inbox.body(stop).value("hitBreakpointIds", Json::array());
    ask("evaluate", {{"expression", "i"}, {"context", "watch"}, {"frameId", 0}});
    const int value = inbox.wait("<evaluate", std::size_t(stop));
    REQUIRE(value >= 0);
    CHECK(inbox.body(value)["result"] == "1");
    ask("continue", {{"threadId", 1}});
    const int thrown = inbox.wait("stopped", std::size_t(stop) + 1);
    REQUIRE(thrown >= 0);
    CHECK(inbox.body(thrown).value("hitBreakpointIds", Json::array()) != hit); // the exception's, not boom's
    CHECK(stopLine(thrown) == 7);
    ask("continue", {{"threadId", 1}});
    const int exited = inbox.wait("exited", std::size_t(thrown));
    REQUIRE(exited >= 0);
    CHECK(inbox.body(exited)["exitCode"] == 20);
    ask("disconnect", Json::object());
    inbox.wait("<disconnect");
    client.reset();
}

TEST_CASE("moving the execution point, and attaching, with gdb")
{
    const std::optional<cm::DebugAdapter> gdb = cm::findDebugAdapter("gdb", "", cm::DebugToolchain::Gcc);
    if (!gdb || cm::findOnPath("c++").empty()) {
        MESSAGE("gdb or c++ isn't installed: skipped");
        return;
    }
    TempDir dir;
    // It lets any debugger attach (Yama's ptrace_scope), then waits a while
    const fs::path source = dir.write("main.cpp", "#include <cstdio>\n"
                                                  "#include <unistd.h>\n"
                                                  "#ifdef __linux__\n"
                                                  "#include <sys/prctl.h>\n"
                                                  "#endif\n"
                                                  "int main(int argc, char**) {\n"
                                                  "#ifdef __linux__\n"
                                                  "    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);\n"
                                                  "#endif\n"
                                                  "    int a = 1;\n"
                                                  "    a = 2;\n"
                                                  "    a = 3;\n"
                                                  "    std::printf(\"a=%d\\n\", a);\n"
                                                  "    for (int i = 0; argc > 1 && i < 300; ++i)\n"
                                                  "        usleep(100000);\n"
                                                  "    return a;\n"
                                                  "}\n");
    const fs::path program = dir.path / "demo";
    auto compiler = cm::Process::start({"c++", "-g", "-O0", source.string(), "-o", program.string()}, dir.path.string(), true);
    REQUIRE(compiler);
    char sink[4096];
    while (compiler->read(sink, sizeof sink)) {
    }
    REQUIRE(compiler->wait() == 0);

    auto session = [&](auto&& body) {
        Inbox inbox;
        cm::DapClient::Options options;
        options.command = gdb->command;
        options.workingDir = dir.path.string();
        options.onEvent = [&](const std::string& name, const Json& b) { inbox.add(name, b); };
        options.onExit = [&](bool) {
            std::lock_guard lock(inbox.mutex);
            inbox.exited = true;
            inbox.changed.notify_all();
        };
        auto client = cm::DapClient::start(options);
        REQUIRE(client);
        auto ask = [&](const std::string& command, Json args) {
            client->request(command, std::move(args), [&, command](const Json& b) { inbox.add("<" + command, b); },
                            [&, command](const std::string& why) { inbox.add("!" + command, {{"why", why}}); });
        };
        ask("initialize", cm::DapClient::initializeArguments("gdb"));
        REQUIRE(inbox.wait("<initialize") >= 0);
        body(inbox, ask);
        ask("disconnect", {{"terminateDebuggee", false}});
        inbox.wait("<disconnect");
        client.reset();
    };

    SUBCASE("set next statement: tbreak and jump")
    {
        session([&](Inbox& inbox, auto& ask) {
            ask("launch", cm::launchArguments(gdb->kind, program, {}, dir.path, {}));
            REQUIRE(inbox.wait("initialized") >= 0);
            ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", {{{"line", 12}}}}});
            ask("configurationDone", Json::object());
            int stop = inbox.wait("stopped");
            REQUIRE(stop >= 0);
            ask("stackTrace", {{"threadId", 1}});
            REQUIRE(inbox.wait("<stackTrace") >= 0);
            // Back to "a = 2;" (line 11, from 0 10), past it again, and a is still 2 there
            ask("evaluate", {{"expression", "tbreak " + cm::gdbLocation(source, 10)}, {"context", "repl"}, {"frameId", 0}});
            ask("evaluate", {{"expression", "jump " + cm::gdbLocation(source, 10)}, {"context", "repl"}, {"frameId", 0}});
            stop = inbox.wait("stopped", std::size_t(stop) + 1);
            REQUIRE(stop >= 0);
            CHECK(inbox.body(stop)["reason"] == "breakpoint");
            const std::size_t after = inbox.events.size();
            ask("stackTrace", {{"threadId", 1}});
            const int trace = inbox.wait("<stackTrace", after);
            REQUIRE(trace >= 0);
            CHECK(inbox.body(trace)["stackFrames"][0]["line"] == 11);
            ask("next", {{"threadId", 1}});
            stop = inbox.wait("stopped", std::size_t(stop) + 1);
            REQUIRE(stop >= 0);
            ask("continue", {{"threadId", 1}});
            const int exited = inbox.wait("exited", std::size_t(stop));
            REQUIRE(exited >= 0);
            CHECK(inbox.body(exited)["exitCode"] == 3);
        });
    }

    SUBCASE("attach to a running process, and detach")
    {
        if (!cm::attachRestriction().empty() && cm::attachRestriction().find("is 1") == std::string::npos) {
            MESSAGE("attaching isn't allowed here: skipped");
            return;
        }
        auto target = cm::Process::start({program.string(), "wait"}, dir.path.string());
        REQUIRE(target);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        int pid = 0;
        for (const cm::ProcessInfo& p : cm::runningProcesses())
            if (p.executable == program)
                pid = p.pid;
        REQUIRE(pid > 0);
        session([&](Inbox& inbox, auto& ask) {
            ask("attach", cm::attachArguments(gdb->kind, pid, program));
            REQUIRE(inbox.wait("initialized") >= 0);
            ask("configurationDone", Json::object());
            const int stop = inbox.wait("stopped");
            REQUIRE(stop >= 0);
            CHECK(inbox.body(stop)["reason"] == "attach");
            CHECK(inbox.wait("<attach") >= 0);
            ask("threads", Json::object());
            const int threads = inbox.wait("<threads");
            REQUIRE(threads >= 0);
            CHECK(inbox.body(threads)["threads"].size() >= 1);
        });
        // Detached, it goes on: stopping it ends it
        target->terminate();
        CHECK(target->wait() == -1);
    }
}

TEST_CASE("a debug session with CodeLLDB")
{
    // CodeLLDB isn't on systems by default: CODEMAN_CODELLDB names its adapter (extension/adapter/codelldb)
    const char* path = std::getenv("CODEMAN_CODELLDB");
    if (!path || !*path || cm::findOnPath("c++").empty()) {
        MESSAGE("CODEMAN_CODELLDB isn't set, or c++ isn't installed: skipped");
        return;
    }
    const std::optional<cm::DebugAdapter> adapter = cm::findDebugAdapter("codelldb", "", cm::DebugToolchain::Clang, path);
    REQUIRE(adapter);
    TempDir dir;
    const fs::path source = dir.write("main.cpp", "#include <cstdio>\n"
                                                  "int twice(int n) {\n"
                                                  "    int r = n * 2;\n"
                                                  "    return r;\n"
                                                  "}\n"
                                                  "int main() {\n"
                                                  "    int x = 0;\n"
                                                  "    for (int i = 1; i <= 4; ++i)\n"
                                                  "        x += twice(i);\n"
                                                  "    std::printf(\"x=%d\\n\", x);\n"
                                                  "    return 5;\n"
                                                  "}\n");
    const fs::path program = dir.path / "demo";
    auto compiler = cm::Process::start({"c++", "-g", "-O0", source.string(), "-o", program.string()}, dir.path.string(), true);
    REQUIRE(compiler);
    char sink[4096];
    while (compiler->read(sink, sizeof sink)) {
    }
    REQUIRE(compiler->wait() == 0);

    Inbox inbox;
    cm::DapClient::Options options;
    options.command = adapter->command;
    options.workingDir = dir.path.string();
    options.onEvent = [&](const std::string& name, const Json& body) { inbox.add(name, body); };
    options.onExit = [&](bool) {
        std::lock_guard lock(inbox.mutex);
        inbox.exited = true;
        inbox.changed.notify_all();
    };
    auto client = cm::DapClient::start(options);
    REQUIRE(client);
    auto ask = [&](const std::string& command, Json args) {
        client->request(command, std::move(args), [&, command](const Json& body) { inbox.add("<" + command, body); },
                        [&, command](const std::string& why) { inbox.add("!" + command, {{"why", why}}); });
    };
    ask("initialize", cm::DapClient::initializeArguments("codelldb"));
    const int init = inbox.wait("<initialize");
    REQUIRE(init >= 0);
    const Json capabilities = inbox.body(init);
    CHECK(capabilities.value("supportsGotoTargetsRequest", false));
    CHECK_FALSE(cm::exceptionFilters(capabilities.value("exceptionBreakpointFilters", Json::array()), true, false).empty());
    ask("launch", cm::launchArguments(adapter->kind, program, {}, dir.path, {}));
    REQUIRE(inbox.wait("initialized") >= 0);
    // twice()'s first line, from its third call: n is 3
    cm::LineBreakpoint b{.file = source, .line = 2, .hitCondition = "3"};
    ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", {cm::breakpointArguments(b, adapter->kind)}}});
    REQUIRE(inbox.wait("<setBreakpoints") >= 0);
    ask("configurationDone", Json::object());
    const int stop = inbox.wait("stopped");
    REQUIRE(stop >= 0);
    const int thread = inbox.body(stop).value("threadId", 0);
    ask("stackTrace", {{"threadId", thread}});
    const int trace = inbox.wait("<stackTrace");
    REQUIRE(trace >= 0);
    const Json frames = inbox.body(trace)["stackFrames"];
    REQUIRE(frames.size() >= 2);
    CHECK(frames[0]["line"] == 3);
    ask("evaluate", {{"expression", "n"}, {"frameId", frames[0]["id"]}, {"context", "watch"}});
    const int value = inbox.wait("<evaluate");
    REQUIRE(value >= 0);
    CHECK(inbox.body(value)["result"] == "3");

    // Set Next Statement: gotoTargets and goto, back to the same line, which stops there
    ask("gotoTargets", {{"source", {{"path", source.string()}}}, {"line", 3}});
    const int targets = inbox.wait("<gotoTargets");
    REQUIRE(targets >= 0);
    REQUIRE_FALSE(inbox.body(targets).value("targets", Json::array()).empty());

    // The rest: the breakpoint goes, and the program ends with its output in output events
    ask("setBreakpoints", {{"source", {{"path", source.string()}}}, {"breakpoints", Json::array()}});
    inbox.wait("<setBreakpoints", std::size_t(stop));
    ask("continue", {{"threadId", thread}});
    const int exited = inbox.wait("exited", std::size_t(stop));
    REQUIRE(exited >= 0);
    CHECK(inbox.body(exited)["exitCode"] == 5);
    bool printed = false;
    {
        std::lock_guard lock(inbox.mutex);
        for (const auto& [name, body] : inbox.events)
            printed = printed || (name == "output" && body.value("output", "").find("x=20") != std::string::npos);
    }
    CHECK(printed);
    ask("disconnect", Json::object());
    inbox.wait("<disconnect");
    client.reset();
}

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <thread>

TEST_CASE("a debug adapter on a port")
{
    // A one-connection adapter: answers initialize, sends an event, then hangs up when told to disconnect
    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(listener >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    REQUIRE(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    socklen_t length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    ::listen(listener, 1);
    const int port = ntohs(address.sin_port);
    std::thread adapter([listener] {
        const int s = ::accept(listener, nullptr, nullptr);
        std::string data;
        char buffer[4096];
        auto reply = [&](const std::string& body) {
            const std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            ::send(s, frame.data(), frame.size(), 0);
        };
        for (;;) {
            const ssize_t got = ::recv(s, buffer, sizeof buffer, 0);
            if (got <= 0)
                break;
            data.append(buffer, std::size_t(got));
            if (data.find("\"initialize\"") != std::string::npos && data.find("answered") == std::string::npos) {
                reply(R"({"seq":1,"type":"response","request_seq":1,"success":true,"command":"initialize","body":{"supportsConfigurationDoneRequest":true}})");
                reply(R"({"seq":2,"type":"event","event":"initialized"})");
                data += "answered";
            }
            if (data.find("\"disconnect\"") != std::string::npos)
                break;
        }
        ::close(s);
    });
    std::atomic<bool> initialized{false};
    std::atomic<bool> exited{false};
    cm::DapClient::Options options;
    options.port = port;
    options.onEvent = [&](const std::string& event, const nlohmann::json&) {
        if (event == "initialized")
            initialized = true;
    };
    options.onExit = [&](bool) { exited = true; };
    auto client = cm::DapClient::start(options);
    REQUIRE(client);
    std::atomic<bool> answered{false};
    client->request("initialize", cm::DapClient::initializeArguments("java"),
                    [&](const nlohmann::json& body) { answered = body.value("supportsConfigurationDoneRequest", false); });
    for (int i = 0; i < 200 && !(answered && initialized); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(answered);
    CHECK(initialized);
    client->request("disconnect", nlohmann::json::object());
    for (int i = 0; i < 200 && !exited; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(exited);
    adapter.join();
    ::close(listener);
    // Nothing listening: no connection
    CHECK(!cm::TcpConnection::connectLocal(port, 100));
}
#endif
