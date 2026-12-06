#include "TempDir.hpp"
#include "core/Process.hpp"
#include "dap/DapClient.hpp"
#include "dap/Debugger.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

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
    CHECK(json[0]["file"] == "/elsewhere/c.cpp");
    CHECK(json[1]["file"] == "a.cpp");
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

TEST_CASE("debug adapters and launching")
{
    using Kind = cm::DebugAdapter::Kind;
    CHECK(cm::adapterKindOf("/usr/bin/gdb") == Kind::Gdb);
    CHECK(cm::adapterKindOf("/usr/bin/lldb-dap-19") == Kind::LldbDap);
    CHECK(cm::adapterKindOf("C:\\LLVM\\bin\\lldb-vscode.exe") == Kind::LldbDap);
    CHECK(cm::adapterCommand(Kind::Gdb, "gdb") == std::vector<std::string>{"gdb", "-q", "-i=dap"});
    CHECK(cm::adapterCommand(Kind::LldbDap, "lldb-dap") == std::vector<std::string>{"lldb-dap"});
    CHECK_FALSE(cm::findDebugAdapter("", "/no/such/debugger", false));

    const Json gdb = cm::launchArguments(Kind::Gdb, "/p/demo", {"a b"}, "/p", {{"X", "1"}});
    CHECK(gdb["program"] == "/p/demo");
    CHECK(gdb["args"] == Json{"a b"});
    CHECK(gdb["env"] == Json{{"X", "1"}});
    CHECK(gdb["stopAtBeginningOfMainSubprogram"] == false);
    const Json lldb = cm::launchArguments(Kind::LldbDap, "/p/demo", {}, "/p", {{"X", "1"}});
    CHECK(lldb["env"] == Json{"X=1"});
    CHECK(lldb["stopOnEntry"] == false);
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
    const std::optional<cm::DebugAdapter> gdb = cm::findDebugAdapter("gdb", "", false);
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
