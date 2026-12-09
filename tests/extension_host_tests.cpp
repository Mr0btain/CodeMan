#include "TempDir.hpp"
#include "core/Process.hpp"
#include "ext/PanelMarkup.hpp"
#include "ext/WasmHost.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

/** The UI thread, played by the test: tasks the host posts wait here until pump() runs them */
struct FakeUi {
    std::mutex mutex;
    std::deque<std::function<void()>> tasks;

    std::vector<std::string> log;
    std::vector<std::string> messages;
    std::vector<std::string> commands;
    std::vector<std::string> executed;
    std::vector<std::string> started;
    std::vector<std::pair<std::string, std::string>> stopped;
    std::map<std::string, std::string> files;
    std::vector<std::string> opened;
    std::vector<std::string> edits;
    std::vector<std::string> status;
    std::vector<std::string> picks;
    /** What input() answers; unset, "Ada, not <value>" */
    std::optional<std::string> inputAnswer;
    std::vector<std::string> servers;
    std::vector<std::string> adapters;
    std::vector<std::string> sessions;
    std::shared_ptr<const cm::PanelNode> panelMarkup;
    /** The tool window as last rendered */
    cm::PanelElement panel;
    int panelUpdates = 0;
    /** The open quick pick's answer, given when the test chooses */
    cm::ExtensionReply<std::optional<std::uint32_t>> pickReply;

    cm::ExtensionServices services()
    {
        cm::ExtensionServices s;
        s.post = [this](std::function<void()> task) {
            std::lock_guard lock(mutex);
            tasks.push_back(std::move(task));
        };
        s.log = [this](const std::string&, cm::ExtensionLevel level, const std::string& line) {
            log.push_back((level == cm::ExtensionLevel::Info ? "" : level == cm::ExtensionLevel::Warning ? "W " : "E ") +
                          line);
        };
        s.showMessage = [this](const std::string&, cm::ExtensionLevel, const std::string& text) {
            messages.push_back(text);
        };
        s.registerCommand = [this](const std::string&, const std::string& id, const std::string& title) {
            commands.push_back(id + "=" + title);
        };
        s.executeCommand = [this](const std::string&, const std::string& id) {
            executed.push_back(id);
            return id == "test.command";
        };
        s.root = []() -> std::optional<std::string> { return std::string("/proj"); };
        s.readFile = [this](const std::string&, const std::string& path, std::string& text) {
            const auto it = files.find(path);
            if (it == files.end())
                return std::string("no file " + path);
            text = it->second;
            return std::string();
        };
        s.writeFile = [this](const std::string&, const std::string& path, const std::string& text) {
            if (path.rfind("/proj/", 0) != 0 || path.find("..") != std::string::npos)
                return path + " isn't in the project";
            files[path] = text;
            return std::string();
        };
        s.listDir = [this](const std::string&, const std::string& path, std::vector<cm::ExtensionDirEntry>& out) {
            for (const auto& [file, text] : files)
                if (file.rfind(path + "/", 0) == 0)
                    out.push_back({file.substr(path.size() + 1), false});
            return std::string();
        };
        s.documents = [] { return std::vector<std::string>{"/proj/a.txt", "/proj/b.txt"}; };
        s.selection = []() -> std::optional<cm::ExtensionSelection> {
            return cm::ExtensionSelection{"/proj/a.txt", {0, 3}, {0, 1}};
        };
        s.open = [this](const std::string&, const std::string& path, std::optional<std::uint32_t> line) {
            opened.push_back(path + ":" + std::to_string(line.value_or(99)));
            return std::string();
        };
        s.applyEdits = [this](const std::string&, const std::string& path, const std::vector<cm::ExtensionEdit>& list) {
            for (const cm::ExtensionEdit& e : list)
                edits.push_back(path + " " + std::to_string(e.start.line) + ":" + std::to_string(e.start.column) + "-" +
                                std::to_string(e.end.line) + ":" + std::to_string(e.end.column) + " " + e.text);
            return std::string();
        };
        s.setStatus = [this](const std::string& ext, const std::string& id, const std::string& text,
                             const std::string& tooltip, const std::optional<std::string>& command) {
            status.push_back(ext + "/" + id + " " + text + " (" + tooltip + ") " + command.value_or("-"));
        };
        s.quickPick = [this](const std::string&, const std::string& title, const std::vector<std::string>& items,
                             cm::ExtensionReply<std::optional<std::uint32_t>> reply) {
            picks.push_back(title + ": " + std::to_string(items.size()));
            pickReply = std::move(reply);
        };
        s.input = [this](const std::string&, const std::string&, const std::string&, const std::string& value,
                         cm::ExtensionReply<std::optional<std::string>> reply) {
            reply(inputAnswer ? *inputAnswer : "Ada, not " + value);
        };
        s.registerLanguageServer = [this](const std::string& ext, const cm::ExtensionLanguageServer& server) {
            std::string command;
            for (const std::string& part : server.command)
                command += " " + part;
            servers.push_back(ext + " " + server.id + " " + server.languages.at(0) + command);
            return std::string();
        };
        s.registerDebugAdapter = [this](const std::string&, const cm::ExtensionDebugAdapter& adapter) {
            adapters.push_back(adapter.id + " " + adapter.command.at(0));
            return std::string();
        };
        s.startDebugging = [this](const std::string&, const std::string& adapter, const std::string& name,
                                  const std::string& configuration) {
            sessions.push_back(adapter + " " + name + " " + configuration);
            return std::string();
        };
        s.setPanel = [this](const std::string&, const std::string& id, std::shared_ptr<const cm::PanelNode> markup,
                            const nlohmann::json& data) {
            if (id != "hello.panel")
                return "there's no tool window " + id;
            panelMarkup = std::move(markup);
            return cm::renderPanel(*panelMarkup, data, panel);
        };
        s.updatePanel = [this](const std::string&, const std::string&, const nlohmann::json& data) {
            ++panelUpdates;
            return panelMarkup ? cm::renderPanel(*panelMarkup, data, panel) : std::string("no markup");
        };
        s.started = [this](const std::string& id) { started.push_back(id); };
        s.stopped = [this](const std::string& id, const std::string& why) { stopped.emplace_back(id, why); };
        return s;
    }

    /** Runs posted tasks until [done], or for [timeout]; whether [done] came true */
    bool pumpUntil(const std::function<bool()>& done, std::chrono::milliseconds timeout = 10s)
    {
        const auto end = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < end) {
            std::deque<std::function<void()>> now;
            {
                std::lock_guard lock(mutex);
                now.swap(tasks);
            }
            for (auto& task : now)
                task();
            if (done())
                return true;
            std::this_thread::sleep_for(1ms);
        }
        return done();
    }

    bool logged(const std::string& line) const
    {
        return std::find(log.begin(), log.end(), line) != log.end();
    }
};

std::string helloWasm()
{
    return readAll(std::filesystem::path(CM_TEST_EXTENSIONS) / "hello.wasm");
}

} // namespace

TEST_CASE("a code extension activates, logs, and adds its commands")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services());
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    CHECK(host.state("hello") == cm::ExtensionHost::State::Running);
    CHECK(ui.logged("activating"));
    // stdout goes to the log by lines; what's left at the end of a call too
    CHECK(ui.logged("from stdout"));
    CHECK(ui.logged("partial"));
    // Only its own commands: "other.thing" is refused, and it's told why
    CHECK(ui.commands == std::vector<std::string>{"hello.greet=Say Hello", "hello.taken=Hijacked"});
    CHECK(ui.logged("W refused"));
}

TEST_CASE("an extension's commands run on its thread and can ask the app for things")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services());
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));

    host.runCommand("hello", "hello.greet");
    REQUIRE(ui.pumpUntil([&] { return !ui.messages.empty(); }));
    CHECK(ui.messages.back() == "Hello from WebAssembly");

    // execute-command waits for the UI thread's answer
    host.runCommand("hello", "hello.run");
    REQUIRE(ui.pumpUntil([&] { return ui.logged("ran test.command"); }));
    CHECK(ui.executed == std::vector<std::string>{"test.command"});

    // A command that returns an error shows it, and the extension keeps running
    host.runCommand("hello", "hello.fail");
    REQUIRE(ui.pumpUntil([&] { return ui.messages.size() == 2; }));
    CHECK(ui.messages.back() == "it didn't work");
    CHECK(host.state("hello") == cm::ExtensionHost::State::Running);
}

TEST_CASE("a flood of log lines from one call is cut off")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionLimits limits;
    limits.postsPerCall = 50;
    cm::ExtensionHost host(ui.services(), limits);
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    ui.log.clear();
    host.runCommand("hello", "hello.spam");
    host.runCommand("hello", "hello.greet");
    REQUIRE(ui.pumpUntil([&] { return !ui.messages.empty(); }));
    CHECK(std::count(ui.log.begin(), ui.log.end(), "spam") == 50);
    CHECK(ui.logged("W (the rest of what this call sent was dropped)"));
}

TEST_CASE("an extension's memory is limited")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services()); // 64 MB
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    host.runCommand("hello", "hello.alloc");
    REQUIRE(ui.pumpUntil([&] { return ui.logged("allocation failed") || ui.logged("allocated 256 MB"); }));
    CHECK(ui.logged("allocation failed"));
    CHECK(host.state("hello") == cm::ExtensionHost::State::Running);

    // With room, the same allocation works: it's the limit that refused it
    FakeUi roomy;
    cm::ExtensionLimits limits;
    limits.memoryBytes = 512ull << 20;
    cm::ExtensionHost big(roomy.services(), limits);
    big.start("hello", helloWasm());
    REQUIRE(roomy.pumpUntil([&] { return !roomy.started.empty(); }));
    big.runCommand("hello", "hello.alloc");
    REQUIRE(roomy.pumpUntil([&] { return roomy.logged("allocation failed") || roomy.logged("allocated 256 MB"); }));
    CHECK(roomy.logged("allocated 256 MB"));
}

TEST_CASE("a call that runs too long stops that extension, and only it")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionLimits limits;
    limits.callTime = 300ms;
    cm::ExtensionHost host(ui.services(), limits);
    host.start("hello", helloWasm());
    host.start("hello2", helloWasm()); // its commands are refused, but it runs
    REQUIRE(ui.pumpUntil([&] { return ui.started.size() == 2; }));

    const auto began = std::chrono::steady_clock::now();
    host.runCommand("hello", "hello.loop");
    REQUIRE(ui.pumpUntil([&] { return !ui.stopped.empty(); }));
    CHECK(std::chrono::steady_clock::now() - began < 3s);
    CHECK(ui.stopped[0].first == "hello");
    CHECK(ui.stopped[0].second == "a call ran longer than 0.3 s");
    CHECK(host.state("hello") == cm::ExtensionHost::State::Stopped);
    CHECK(host.state("hello2") == cm::ExtensionHost::State::Running);

    // Commands for a stopped extension do nothing; it can be started again
    host.runCommand("hello", "hello.greet");
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return ui.started.size() == 3; }));
    host.runCommand("hello", "hello.greet");
    REQUIRE(ui.pumpUntil([&] { return ui.messages.size() == 1; }));
}

TEST_CASE("a trap stops the extension with its cause")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services());
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    host.runCommand("hello", "hello.trap");
    REQUIRE(ui.pumpUntil([&] { return !ui.stopped.empty(); }));
    CHECK(ui.stopped[0].second == "wasm trap: wasm `unreachable` instruction executed");
    // The whole message, with its backtrace, is in the log
    CHECK(std::any_of(ui.log.begin(), ui.log.end(),
                      [](const std::string& line) { return line.find("backtrace") != std::string::npos; }));
}

TEST_CASE("stopping an extension interrupts what it's doing")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionLimits limits;
    limits.callTime = 60s;
    cm::ExtensionHost host(ui.services(), limits);
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    host.runCommand("hello", "hello.loop");
    std::this_thread::sleep_for(50ms);
    const auto began = std::chrono::steady_clock::now();
    host.stop("hello");
    CHECK(std::chrono::steady_clock::now() - began < 1s);
    CHECK(host.state("hello") == cm::ExtensionHost::State::Stopped);
    REQUIRE(ui.pumpUntil([&] { return !ui.stopped.empty(); }));
    CHECK(ui.stopped[0].second.empty()); // stopped on purpose: no error to show
}

TEST_CASE("stopping an extension that waits for the app doesn't wait for the app")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services());
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    host.runCommand("hello", "hello.run");
    // Its execute-command is posted, and never answered: the test doesn't pump
    std::this_thread::sleep_for(100ms);
    host.stop("hello");
    CHECK(host.state("hello") == cm::ExtensionHost::State::Stopped);
}

TEST_CASE("what isn't a CodeMan extension is refused with a reason")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    cm::ExtensionHost host(ui.services());
    host.start("junk", "not wasm at all");
    // A core module, not a component
    host.start("core", std::string("\0asm\x01\0\0\0", 8));
    REQUIRE(ui.pumpUntil([&] { return ui.stopped.size() == 2; }));
    for (const auto& [id, why] : ui.stopped)
        CHECK(why.find("not a WebAssembly component CodeMan can load") == 0);
}

TEST_CASE("destroying the host stops every extension, and calls nothing after")
{
    if (!cm::ExtensionHost::available())
        return;
    FakeUi ui;
    {
        cm::ExtensionLimits limits;
        limits.callTime = 60s;
        cm::ExtensionHost host(ui.services(), limits);
        host.start("hello", helloWasm());
        REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
        host.runCommand("hello", "hello.loop");
        std::this_thread::sleep_for(50ms);
    }
    ui.pumpUntil([] { return false; }, 50ms);
    CHECK(ui.stopped.empty());
}

namespace {

/** A host with the test extension running in it */
struct Running {
    FakeUi ui;
    cm::ExtensionHost host;
    explicit Running(cm::ExtensionLimits limits = {}, std::uint32_t permissions = 0) : host(ui.services(), limits)
    {
        host.start("hello", helloWasm(), permissions, "/exts/hello");
        REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
        ui.log.clear();
    }
    /** Runs [command] and waits until [line] is logged */
    bool run(const std::string& command, const std::string& line)
    {
        host.runCommand("hello", command);
        return ui.pumpUntil([&] { return ui.logged(line); });
    }
};

} // namespace

TEST_CASE("an extension reads and writes the project's files through the app")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    REQUIRE(r.run("hello.files", "outside refused: /proj/../outside.txt isn't in the project"));
    CHECK(r.ui.files["/proj/out/hello.txt"] == "written by hello\n");
    CHECK(r.ui.logged("wrote"));
    CHECK(r.ui.logged("read written by hello\n"));
    CHECK(r.ui.logged("file hello.txt"));
    CHECK_FALSE(r.ui.logged("wrote outside"));

    REQUIRE(r.run("hello.docs", "doc /proj/b.txt"));
    CHECK(r.ui.logged("doc /proj/a.txt"));
    REQUIRE(r.run("hello.open", "opened"));
    CHECK(r.ui.opened == std::vector<std::string>{"/proj/out/hello.txt:0"});
}

TEST_CASE("an extension edits the focused document's selection, as positions")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    REQUIRE(r.run("hello.wrap", "wrapped /proj/a.txt"));
    // The selection is from column 3 back to column 1: the extension puts them in order
    CHECK(r.ui.edits == std::vector<std::string>{"/proj/a.txt 0:1-0:1 <<", "/proj/a.txt 0:3-0:3 >>"});
}

TEST_CASE("an extension sets status bar items, and asks the user things")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.runCommand("hello", "hello.status");
    REQUIRE(r.ui.pumpUntil([&] { return !r.ui.status.empty(); }));
    CHECK(r.ui.status[0] == "hello/hello Hello! (From the hello extension) hello.greet");

    REQUIRE(r.run("hello.ask", "typed Ada, not World"));

    // A quick pick waits for the user, however long: that isn't the call's time
    cm::ExtensionLimits quick;
    quick.callTime = std::chrono::milliseconds(300);
    Running slow(quick);
    slow.host.runCommand("hello", "hello.pick");
    REQUIRE(slow.ui.pumpUntil([&] { return bool(slow.ui.pickReply); }));
    CHECK(slow.ui.picks == std::vector<std::string>{"Pick a fruit: 3"});
    slow.ui.pumpUntil([] { return false; }, std::chrono::milliseconds(600));
    std::exchange(slow.ui.pickReply, nullptr)(1);
    REQUIRE(slow.ui.pumpUntil([&] { return slow.ui.logged("picked Banana"); }));
    CHECK(slow.host.state("hello") == cm::ExtensionHost::State::Running);

    // Closed without a choice
    slow.host.runCommand("hello", "hello.pick");
    REQUIRE(slow.ui.pumpUntil([&] { return bool(slow.ui.pickReply); }));
    auto reply = std::exchange(slow.ui.pickReply, nullptr);
    reply(std::nullopt);
    reply(2); // a second answer is ignored
    REQUIRE(slow.ui.pumpUntil([&] { return slow.ui.logged("picked nothing"); }));
    CHECK_FALSE(slow.ui.logged("picked Cherry"));
}

TEST_CASE("an extension is told of what it subscribed to, and a busy one gets one change per document")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.event({cm::ExtensionEvent::Kind::Saved, "/proj/a.txt"});
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.logged("event saved /proj/a.txt"); }));
    r.host.event({cm::ExtensionEvent::Kind::ProjectOpened, "/proj"});
    r.host.event({cm::ExtensionEvent::Kind::ProjectClosed, ""});
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.logged("event project closed"); }));
    CHECK(r.ui.logged("event project /proj"));
    // Not subscribed to: opened and closed
    r.host.event({cm::ExtensionEvent::Kind::Opened, "/proj/a.txt"});

    // Busy in a quick pick while a document changes three times
    r.host.runCommand("hello", "hello.pick");
    REQUIRE(r.ui.pumpUntil([&] { return bool(r.ui.pickReply); }));
    for (int i = 0; i < 3; ++i)
        r.host.event({cm::ExtensionEvent::Kind::Changed, "/proj/a.txt"});
    r.host.event({cm::ExtensionEvent::Kind::Changed, "/proj/b.txt"});
    std::exchange(r.ui.pickReply, nullptr)(0);
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.logged("event changed /proj/b.txt"); }));
    CHECK(std::count(r.ui.log.begin(), r.ui.log.end(), "event changed /proj/a.txt") == 1);
    CHECK_FALSE(r.ui.logged("event other"));
}

TEST_CASE("an extension waiting for the user can still be stopped")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.runCommand("hello", "hello.pick");
    REQUIRE(r.ui.pumpUntil([&] { return bool(r.ui.pickReply); }));
    const auto began = std::chrono::steady_clock::now();
    r.host.stop("hello");
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(1));
    // The user answering afterwards does nothing
    std::exchange(r.ui.pickReply, nullptr)(0);
    r.ui.pumpUntil([] { return false; }, std::chrono::milliseconds(50));
    CHECK_FALSE(r.ui.logged("picked Apple"));
}

TEST_CASE("a line of output that never ends is logged in pieces, not kept growing")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.runCommand("hello", "hello.longline");
    r.host.runCommand("hello", "hello.greet");
    REQUIRE(r.ui.pumpUntil([&] { return !r.ui.messages.empty(); }));
    // 100 KB in pieces of a little over 8 KB, each cut to 8 KB
    CHECK(r.ui.log.size() >= 10);
    for (const std::string& line : r.ui.log)
        CHECK(line.size() <= 8 * 1024 + 3);
}

TEST_CASE("without permissions, an extension can't run a program, make a request or start a server")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    REQUIRE(r.run("hello.granted", "granted nothing"));
    REQUIRE(r.run("hello.cat", "run refused: the extension doesn't have the process permission: ask for it in the "
                               "manifest's \"permissions\""));
    REQUIRE(r.run("hello.server", "server refused: the extension doesn't have the process permission: ask for it in "
                                  "the manifest's \"permissions\""));
    REQUIRE(r.run("hello.debug", "adapter refused: the extension doesn't have the process permission: ask for it in "
                                 "the manifest's \"permissions\""));
    r.ui.inputAnswer = "https://example.com/";
    REQUIRE(r.run("hello.fetch", "fetch failed: the extension doesn't have the network permission: ask for it in the "
                                 "manifest's \"permissions\""));
    CHECK(r.ui.servers.empty());
    CHECK(r.ui.adapters.empty());
}

TEST_CASE("with process, an extension runs programs, and starts servers and debug adapters")
{
    if (!cm::ExtensionHost::available() || cm::findOnPath("cat").empty())
        return;
    Running r({}, cm::PermissionProcess);
    REQUIRE(r.run("hello.granted", "granted process"));
    REQUIRE(r.run("hello.cat", "exit 0: piped in"));
    // A relative program with a folder is in the extension's; a bare name is found on PATH later
    REQUIRE(r.run("hello.server", "server added"));
    CHECK(r.ui.servers == std::vector<std::string>{"hello hello.lsp cpp /exts/hello/bin/hello-lsp --stdio"});
    REQUIRE(r.run("hello.debug", "debugging"));
    CHECK(r.ui.adapters == std::vector<std::string>{"hello.dap hello-dap"});
    CHECK(r.ui.sessions == std::vector<std::string>{R"(hello.dap Hello Session {"program": "demo"})"});

    // Taken away while it runs: refused from the next call on
    r.host.setPermissions("hello", 0);
    REQUIRE(r.run("hello.granted", "granted nothing"));
    REQUIRE(r.run("hello.cat", "run refused: the extension doesn't have the process permission: ask for it in the "
                               "manifest's \"permissions\""));
}

TEST_CASE("waiting for a program isn't the call's time, and stopping the extension ends the program")
{
    if (!cm::ExtensionHost::available() || cm::findOnPath("sleep").empty())
        return;
    cm::ExtensionLimits quick;
    quick.callTime = std::chrono::milliseconds(300);
    Running r(quick, cm::PermissionProcess);
    r.host.runCommand("hello", "hello.sleep");
    r.ui.pumpUntil([] { return false; }, std::chrono::milliseconds(800));
    CHECK(r.host.state("hello") == cm::ExtensionHost::State::Running);
    const auto began = std::chrono::steady_clock::now();
    r.host.stop("hello");
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(2));
    r.ui.pumpUntil([] { return false; }, std::chrono::milliseconds(50));
    CHECK_FALSE(r.ui.logged("slept"));
}

TEST_CASE("with network, an extension makes HTTP requests, and only HTTP ones")
{
    if (!cm::ExtensionHost::available() || cm::findOnPath("curl").empty())
        return;
    Running r({}, cm::PermissionNetwork);
    // file:// would read files the network permission doesn't cover
    r.ui.inputAnswer = "file:///etc/passwd";
    REQUIRE(r.run("hello.fetch", "fetch failed: only http and https URLs can be fetched"));
    r.ui.inputAnswer = "FILE:///etc/passwd";
    REQUIRE(r.run("hello.fetch", "fetch failed: only http and https URLs can be fetched"));
    // Nothing listens on port 9 here: no answer is an error
    r.ui.inputAnswer = "http://127.0.0.1:9/";
    r.host.runCommand("hello", "hello.fetch");
    REQUIRE(r.ui.pumpUntil([&] {
        return std::any_of(r.ui.log.begin(), r.ui.log.end(), [](const std::string& l) { return l.rfind("fetch failed: ", 0) == 0; });
    }));

    // A server of our own, if there's Python to be one
    const std::string python = cm::findOnPath("python3");
    if (python.empty())
        return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "codeman-fetch-test";
    std::filesystem::create_directories(dir);
    {
        std::ofstream(dir / "hello.txt") << "served";
    }
    const int port = 18000 + int(std::chrono::steady_clock::now().time_since_epoch().count() % 1000);
    auto server = cm::Process::start({python, "-m", "http.server", std::to_string(port), "--bind", "127.0.0.1"},
                                     dir.string(), true);
    REQUIRE(server);
    r.ui.inputAnswer = "http://127.0.0.1:" + std::to_string(port) + "/hello.txt";
    bool served = false;
    for (int attempt = 0; attempt < 20 && !served; ++attempt) {
        const std::size_t before = r.ui.log.size();
        r.host.runCommand("hello", "hello.fetch");
        REQUIRE(r.ui.pumpUntil([&] { return r.ui.log.size() > before; }, 30s));
        served = r.ui.logged("status 200: served");
        if (!served)
            std::this_thread::sleep_for(100ms);
    }
    CHECK(served);
    // Any answer is a response, a 404 too
    r.ui.inputAnswer = "http://127.0.0.1:" + std::to_string(port) + "/missing";
    r.ui.log.clear();
    r.host.runCommand("hello", "hello.fetch");
    CHECK(r.ui.pumpUntil([&] {
        return std::any_of(r.ui.log.begin(), r.ui.log.end(), [](const std::string& l) { return l.rfind("status 404: ", 0) == 0; });
    }));
    server->terminate();
    server->wait();
    std::filesystem::remove_all(dir);
}

namespace {

/** The first element with [tag] in [e], depth first */
const cm::PanelElement* findTag(const cm::PanelElement& e, const std::string& tag)
{
    if (e.tag == tag)
        return &e;
    for (const cm::PanelElement& child : e.children)
        if (const cm::PanelElement* found = findTag(child, tag))
            return found;
    return nullptr;
}

std::vector<std::string> itemTitles(const cm::PanelElement& e)
{
    std::vector<std::string> out;
    if (e.tag == "item")
        out.push_back(e.attr("title"));
    for (const cm::PanelElement& child : e.children)
        for (std::string& title : itemTitles(child))
            out.push_back(std::move(title));
    return out;
}

} // namespace

TEST_CASE("an extension fills its tool window, and hears what's done in it")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.panelEvent("hello", "hello.panel", "shown", "");
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.panelMarkup != nullptr; }));
    CHECK(r.ui.logged("panel shown"));
    REQUIRE(findTag(r.ui.panel, "text"));
    CHECK(findTag(r.ui.panel, "text")->text == "Clicked 0 times");
    CHECK(itemTitles(r.ui.panel) == std::vector<std::string>{"Apple", "Banana", "Cherry"});

    r.host.panelEvent("hello", "hello.panel", "add", "one");
    r.host.panelEvent("hello", "hello.panel", "add", "one");
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.panelUpdates == 2; }));
    CHECK(findTag(r.ui.panel, "text")->text == "Clicked 2 times");
    CHECK(r.ui.logged("add one"));

    r.host.panelEvent("hello", "hello.panel", "filter", "an", true);
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.logged("filter an"); }));
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.panelUpdates == 3; }));
    CHECK(itemTitles(r.ui.panel) == std::vector<std::string>{"Banana"});
    CHECK(findTag(r.ui.panel, "field")->attr("value") == "an");

    r.host.panelEvent("hello", "hello.panel", "open", "Banana");
    r.host.panelEvent("hello", "hello.panel", "toggle", "true");
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.logged("toggle true"); }));
    CHECK(r.ui.logged("open Banana"));
}

TEST_CASE("typing in an extension's field while it's busy reaches it once, with the latest text")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    r.host.runCommand("hello", "hello.panel");
    // Busy, waiting for a quick pick, while four keys are typed
    r.host.runCommand("hello", "hello.pick");
    REQUIRE(r.ui.pumpUntil([&] { return bool(r.ui.pickReply); }));
    for (const char* typed : {"C", "Ch", "Che", "Cher"})
        r.host.panelEvent("hello", "hello.panel", "filter", typed, true);
    // Clicks aren't merged: each is one
    r.host.panelEvent("hello", "hello.panel", "add", "one");
    r.host.panelEvent("hello", "hello.panel", "add", "one");
    std::exchange(r.ui.pickReply, nullptr)(0);
    REQUIRE(r.ui.pumpUntil([&] { return r.ui.panelUpdates == 3; }));
    CHECK(std::count_if(r.ui.log.begin(), r.ui.log.end(), [](const std::string& l) { return l.rfind("filter ", 0) == 0; }) == 1);
    CHECK(r.ui.logged("filter Cher"));
    CHECK(std::count(r.ui.log.begin(), r.ui.log.end(), "add one") == 2);
    CHECK(itemTitles(r.ui.panel) == std::vector<std::string>{"Cherry"});
}

TEST_CASE("a tool window takes only CodeMan's markup, and only one the extension declared")
{
    if (!cm::ExtensionHost::available())
        return;
    Running r;
    REQUIRE(r.run("hello.badpanel", "panel refused: there's no tool window hello.nope"));
    CHECK(r.ui.logged("panel refused: line 2: there's no element <img>"));
    CHECK(r.ui.panelMarkup == nullptr);
}

TEST_CASE("the SDK's templates run: Word Count counts the document, and the selection")
{
    if (!cm::ExtensionHost::available())
        return;
    for (const char* file : {"wordcount-cpp.wasm", "wordcount-rust.wasm"}) {
        const std::filesystem::path path = std::filesystem::path(CM_TEST_EXTENSIONS) / file;
        if (!std::filesystem::exists(path)) {
            MESSAGE("not built: " << std::string(file)); // the Rust one needs cargo's wasm32-wasip2 target (tests/extensions/build.sh)
            continue;
        }
        CAPTURE(file);
        FakeUi ui;
        ui.files["/proj/a.txt"] = "one two  three\nfour\n"; // the selection is (0,3) back to (0,1): "ne"
        cm::ExtensionHost host(ui.services());
        host.start("wordcount", readAll(path));
        REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
        // Activate shows the focused document's count
        REQUIRE(ui.pumpUntil([&] { return !ui.status.empty(); }));
        CHECK(ui.status.back() ==
              "wordcount/wordcount.status 4 words (Words in this document; click to count the selection) wordcount.count");

        host.runCommand("wordcount", "wordcount.count");
        REQUIRE(ui.pumpUntil([&] { return !ui.messages.empty(); }));
        CHECK(ui.messages.back() == "1 word selected");

        // It subscribed to changes: the status follows the text
        ui.files["/proj/a.txt"] = "just one";
        host.event({cm::ExtensionEvent::Kind::Changed, "/proj/a.txt"});
        REQUIRE(ui.pumpUntil([&] { return ui.status.back().find(" 2 words ") != std::string::npos; }));

        host.runCommand("wordcount", "wordcount.nope");
        REQUIRE(ui.pumpUntil([&] { return ui.messages.size() == 2; }));
        CHECK(ui.messages.back() == "no command wordcount.nope");
        CHECK(host.state("wordcount") == cm::ExtensionHost::State::Running);
        CHECK(ui.stopped.empty());
    }
}
