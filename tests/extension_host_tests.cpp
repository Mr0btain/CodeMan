#include "TempDir.hpp"
#include "ext/WasmHost.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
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
    limits.logLinesPerCall = 50;
    cm::ExtensionHost host(ui.services(), limits);
    host.start("hello", helloWasm());
    REQUIRE(ui.pumpUntil([&] { return !ui.started.empty(); }));
    ui.log.clear();
    host.runCommand("hello", "hello.spam");
    host.runCommand("hello", "hello.greet");
    REQUIRE(ui.pumpUntil([&] { return !ui.messages.empty(); }));
    CHECK(std::count(ui.log.begin(), ui.log.end(), "spam") == 50);
    CHECK(ui.logged("W (more lines from this call were dropped)"));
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
