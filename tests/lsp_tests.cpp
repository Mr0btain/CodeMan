#include "lsp/LspClient.hpp"
#include "ui/Markdown.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

/** Waits for [done] for up to 10 s */
template <typename Done>
bool waitFor(std::mutex& mutex, std::condition_variable& changed, Done done)
{
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(10), done);
}

} // namespace

TEST_CASE("LspClient talks to a server over stdio")
{
    auto client = cm::LspClient::start({{CM_FAKE_LSP_SERVER}, "."});
    REQUIRE(client);

    std::mutex mutex;
    std::condition_variable changed;
    std::string encoding;
    std::vector<std::vector<cm::Diagnostic>> received;
    client->onReady([&](const std::string& e) {
        std::lock_guard lock(mutex);
        encoding = e;
        changed.notify_all();
    });
    client->onDiagnostics([&](const std::string&, std::vector<cm::Diagnostic> diagnostics) {
        std::lock_guard lock(mutex);
        received.push_back(std::move(diagnostics));
        changed.notify_all();
    });

    REQUIRE(waitFor(mutex, changed, [&] { return !encoding.empty(); }));
    CHECK(encoding == "utf-8");
    CHECK(client->ready());

    const std::string uri = cm::LspClient::fileUri("example.cpp");
    CHECK(uri.rfind("file:///", 0) == 0);
    client->didOpen(uri, "cpp", "int main() {}\n");
    REQUIRE(waitFor(mutex, changed, [&] { return received.size() == 1; }));
    REQUIRE(received[0].size() == 1);
    CHECK(received[0][0].message == "text is 14 bytes");
    CHECK(received[0][0].start.line == 1);
    CHECK(received[0][0].start.character == 2);
    CHECK(received[0][0].severity == 1);

    client->didChange(uri, "int main() { return 0; }\n");
    REQUIRE(waitFor(mutex, changed, [&] { return received.size() == 2; }));
    CHECK(received[1][0].message == "text is 25 bytes");

    client->shutdown();
}

TEST_CASE("starting a server that doesn't exist fails cleanly")
{
    CHECK_FALSE(cm::LspClient::start({{"codeman-no-such-language-server"}, "."}));
}

namespace {

/** A started fake server, ready, with helpers for waiting on answers */
struct FakeServer {
    std::unique_ptr<cm::LspClient> client;
    std::mutex mutex;
    std::condition_variable changed;
    bool ready = false;
    std::vector<std::string> diagnostics; // each publish's message
    std::vector<cm::LspProgress> progress;
    int exits = 0;
    bool exitExpected = false;

    FakeServer()
    {
        client = cm::LspClient::start({{CM_FAKE_LSP_SERVER}, "."});
        REQUIRE(client);
        client->onReady([this](const std::string&) { update([&] { ready = true; }); });
        client->onDiagnostics([this](const std::string&, std::vector<cm::Diagnostic> d) {
            update([&] { diagnostics.push_back(d.empty() ? "" : d[0].message); });
        });
        client->onProgress([this](const cm::LspProgress& p) { update([&] { progress.push_back(p); }); });
        client->onExit([this](bool expected) {
            update([&] {
                ++exits;
                exitExpected = expected;
            });
        });
        REQUIRE(wait([&] { return ready; }));
    }

    template <typename F>
    void update(F f)
    {
        std::lock_guard lock(mutex);
        f();
        changed.notify_all();
    }
    template <typename Done>
    bool wait(Done done)
    {
        return waitFor(mutex, changed, done);
    }
    /** A request's result, or its error with "error:" in front */
    std::string call(const std::string& method, nlohmann::json params)
    {
        std::string answer;
        bool done = false;
        client->request(
            method, std::move(params), [&](const nlohmann::json& r) { update([&] { answer = r.dump(); done = true; }); },
            [&](const nlohmann::json& e) { update([&] { answer = "error:" + e.value("message", ""); done = true; }); });
        wait([&] { return done; });
        return answer;
    }
};

} // namespace

TEST_CASE("LspClient sends incremental changes the server can apply in order")
{
    FakeServer server;
    CHECK(server.client->syncKind() == 2);
    CHECK(server.client->utf8());
    CHECK(server.client->supports("hoverProvider"));
    CHECK_FALSE(server.client->supports("renameProvider"));

    const std::string uri = cm::LspClient::fileUri("incremental.cpp");
    server.client->didOpen(uri, "cpp", "int a;\nint b;\n");
    REQUIRE(server.wait([&] { return server.diagnostics.size() == 1; }));
    // Two changes in one notification: the second's range is in the text the first left
    server.client->didChange(uri, std::vector<cm::LspTextChange>{
                                      {{{0, 4}, {0, 5}}, "alpha"},        // int alpha;
                                      {{{1, 0}, {1, 3}}, "long\nlong"}}); // long\nlong b;
    REQUIRE(server.wait([&] { return server.diagnostics.size() == 2; }));
    CHECK(server.call("codeman/text", {{"uri", uri}}) == nlohmann::json("int alpha;\nlong\nlong b;\n").dump());
    // Progress came with the open: begin, then end
    REQUIRE(server.progress.size() >= 2);
    CHECK(server.progress[0].title == "indexing");
    CHECK_FALSE(server.progress[0].done);
    CHECK(server.progress[1].done);
}

TEST_CASE("LspClient requests: results, LocationLinks, cancelling, and a server that crashes")
{
    FakeServer server;
    const std::string uri = cm::LspClient::fileUri("requests.cpp");
    server.client->didOpen(uri, "cpp", "int main() {}\n");
    const std::string hover = server.call("textDocument/hover", {{"textDocument", {{"uri", uri}}}, {"position", {{"line", 0}, {"character", 5}}}});
    CHECK(hover.find("hover at 0:5") != std::string::npos);
    const std::string definition =
        server.call("textDocument/definition", {{"textDocument", {{"uri", uri}}}, {"position", {{"line", 0}, {"character", 5}}}});
    CHECK(definition.find("targetSelectionRange") != std::string::npos);

    // A cancelled request's handlers never run
    bool answered = false;
    const int id = server.client->request("slow", nlohmann::json::object(), [&](const nlohmann::json&) { answered = true; },
                                          [&](const nlohmann::json&) { answered = true; });
    server.client->cancel(id);
    CHECK(server.call("codeman/text", {{"uri", uri}}).find("int main") != std::string::npos); // the cancel's answer came first
    CHECK_FALSE(answered);
    CHECK(server.client->pendingRequests() == 0);

    // A crash fails what's waiting and reports an unexpected exit
    std::string failed;
    server.client->request("slow", nlohmann::json::object(), {},
                           [&](const nlohmann::json& e) { server.update([&] { failed = e.value("message", ""); }); });
    server.client->notify("crash", nlohmann::json::object());
    REQUIRE(server.wait([&] { return server.exits == 1 && !failed.empty(); }));
    CHECK_FALSE(server.exitExpected);
    CHECK(failed == "the language server exited");
    CHECK_FALSE(server.client->ready());
}

TEST_CASE("file URIs and paths convert both ways")
{
    const std::string uri = cm::LspClient::fileUri("/tmp/a b/c#.cpp");
    CHECK(uri == "file:///tmp/a%20b/c%23.cpp");
    CHECK(cm::LspClient::uriPath(uri) == std::filesystem::path("/tmp/a b/c#.cpp").make_preferred().string());
    CHECK(cm::LspClient::uriPath("https://example.com/x").empty());
}

TEST_CASE("hover markdown becomes popup RML")
{
    // clangd's shape: a heading, a rule, a line ending in two spaces, a list, and a code block
    const std::string markdown = "### function `area`  \n\n---\n→ `int`  \nParameters:  \n- `const Point & p`\n\n---\n"
                                 "```cpp\nint area(const Point &p)\n  // indented\n```";
    const std::string rml = cm::markdownToRml(markdown);
    CHECK(rml.find("<div class=\"cm-hover-title tm-label\">function <span class=\"cm-hover-mono\">area</span></div>") == 0);
    CHECK(rml.find("<span class=\"cm-hover-mono\">int</span><br/>Parameters:") != std::string::npos);
    CHECK(rml.find("• <span class=\"cm-hover-mono\">const Point &amp; p</span>") != std::string::npos);
    CHECK(rml.find("int area(const Point &amp;p)<br/>&#160;&#160;// indented") != std::string::npos);
    CHECK(rml.find("<div class=\"cm-hover-rule\"/>") != std::string::npos);
    CHECK(rml.rfind("</div>") == rml.size() - 6);
    CHECK(cm::markdownToRml("a \\_b\\_ **c** <d>") == "<div class=\"cm-hover-text\">a _b_ <span class=\"cm-hover-bold\">c</span> &lt;d&gt;</div>");

    // Odd input a server could send doesn't throw
    CHECK_NOTHROW(cm::markdownToRml("###\n#\n# \n`\n**\n```"));
    CHECK(cm::markdownToRml("###") == "");

    using Json = nlohmann::json;
    CHECK(cm::lspMarkupToMarkdown(Json{{"kind", "markdown"}, {"value", "x"}}) == "x");
    CHECK(cm::lspMarkupToMarkdown(Json("plain")) == "plain");
    CHECK(cm::lspMarkupToMarkdown(Json::array({Json{{"language", "cpp"}, {"value", "int x"}}, "doc"})) ==
          "```cpp\nint x\n```\n\n---\n\ndoc");
}

TEST_CASE("a server's workspace/applyEdit is answered when the app has applied it")
{
    FakeServer server;
    std::mutex mutex;
    std::condition_variable done;
    nlohmann::json reply;
    bool answered = false;
    auto run = [&] {
        answered = false;
        server.client->request("workspace/executeCommand", {{"command", "fix"}}, [&](const nlohmann::json& result) {
            std::lock_guard lock(mutex);
            reply = result;
            answered = true;
            done.notify_all();
        });
        std::unique_lock lock(mutex);
        return done.wait_for(lock, std::chrono::seconds(5), [&] { return answered; });
    };
    // Nothing applies edits yet: refused
    REQUIRE(run());
    CHECK(reply.value("applied", true) == false);

    // The handler gets the edit and replies later, from another thread
    nlohmann::json seen;
    std::thread later;
    server.client->onApplyEdit([&](const nlohmann::json& edit, cm::LspClient::ApplyReply answer) {
        seen = edit;
        later = std::thread([answer] { answer(true, ""); });
    });
    REQUIRE(run());
    later.join();
    CHECK(reply.value("applied", false) == true);
    CHECK(seen.contains("changes"));
}

TEST_CASE("LSP globs")
{
    using cm::LspClient;
    CHECK(LspClient::globMatch("**/*.kt", "src/main/kotlin/A.kt"));
    CHECK(LspClient::globMatch("**/*.kt", "A.kt"));
    CHECK_FALSE(LspClient::globMatch("**/*.kt", "A.kts"));
    CHECK(LspClient::globMatch("**/*.{kt,kts}", "build.gradle.kts"));
    CHECK(LspClient::globMatch("*.java", "A.java"));
    CHECK_FALSE(LspClient::globMatch("*.java", "src/A.java")); // * stays in its segment
    CHECK(LspClient::globMatch("src/**/test/*.java", "src/test/X.java"));
    CHECK(LspClient::globMatch("src/**/test/*.java", "src/a/b/test/X.java"));
    CHECK_FALSE(LspClient::globMatch("src/**/test/*.java", "src/a/btest/X.java"));
    CHECK(LspClient::globMatch("**/build.gradle", "/home/x/app/build.gradle"));
    CHECK(LspClient::globMatch("**", "anything/at/all"));
    CHECK(LspClient::globMatch("file?.[a-c]", "file1.b"));
    CHECK_FALSE(LspClient::globMatch("file?.[!a-c]", "file1.b"));
    CHECK(LspClient::globMatch("**/{pom.xml,*.gradle{,.kts}}", "m/build.gradle.kts"));
}

TEST_CASE("files changed on disk reach a server that watches them")
{
    FakeServer server;
    using Change = cm::LspClient::FileChange;
    const std::string kt = fs::absolute("src/A.kt").string(), pom = fs::absolute("pom.xml").string();
    // Watching nothing yet: nothing's sent
    CHECK(server.client->filesChanged({{kt, Change::Created}}) == 0);
    std::mutex mutex;
    std::condition_variable done;
    bool registered = false;
    server.client->request("codeman/watch", nlohmann::json::object(), [&](const nlohmann::json&) {
        std::lock_guard lock(mutex);
        registered = true;
        done.notify_all();
    });
    REQUIRE(waitFor(mutex, done, [&] { return registered; }));
    // Kotlin files every way; pom.xml only when made; other files not at all
    CHECK(server.client->filesChanged({{kt, Change::Created}, {fs::absolute("B.java").string(), Change::Created},
                                       {pom, Change::Changed}, {pom, Change::Created}, {kt, Change::Deleted}}) == 3);
    nlohmann::json seen;
    bool answered = false;
    server.client->request("codeman/watched", nlohmann::json::object(), [&](const nlohmann::json& result) {
        std::lock_guard lock(mutex);
        seen = result;
        answered = true;
        done.notify_all();
    });
    REQUIRE(waitFor(mutex, done, [&] { return answered; }));
    REQUIRE(seen.size() == 3);
    CHECK(seen[0]["uri"] == cm::LspClient::fileUri(kt));
    CHECK(seen[0]["type"] == 1);
    CHECK(seen[1]["uri"] == cm::LspClient::fileUri(pom));
    CHECK(seen[2]["type"] == 3);
}

TEST_CASE("pull diagnostics, for a server that doesn't publish them")
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> received;
    bool ready = false;
    cm::LspClient::Options options{{CM_FAKE_LSP_SERVER}, "."};
    options.environment = {{"FAKE_LSP_PULL", "1"}};
    auto client = cm::LspClient::start(options);
    REQUIRE(client);
    client->onReady([&](const std::string&) {
        std::lock_guard lock(mutex);
        ready = true;
        changed.notify_all();
    });
    client->onDiagnostics([&](const std::string&, std::vector<cm::Diagnostic> d) {
        std::lock_guard lock(mutex);
        received.push_back(d.empty() ? "" : d[0].message);
        changed.notify_all();
    });
    std::atomic<int> refreshes{0};
    client->onDiagnosticsRefresh([&] { ++refreshes; });
    auto wait = [&](auto done) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(5), done);
    };
    REQUIRE(wait([&] { return ready; }));
    CHECK(client->pullsDiagnostics()); // the environment reached the server: it's in pull mode
    const std::string uri = cm::LspClient::fileUri("/tmp/pulled.cpp");
    client->didOpen(uri, "cpp", "abc");
    client->pullDiagnostics(uri);
    REQUIRE(wait([&] { return received.size() == 1; }));
    CHECK(received[0] == "text is 3 bytes");
    // Unchanged: nothing new is published
    client->pullDiagnostics(uri);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(received.size() == 1);
    // Changed: the new ones
    client->didChange(uri, std::vector<cm::LspTextChange>{{{{0, 3}, {0, 3}}, "de"}});
    client->pullDiagnostics(uri);
    REQUIRE(wait([&] { return received.size() == 2; }));
    CHECK(received[1] == "text is 5 bytes");
    // The server asks for a refresh
    bool answered = false;
    client->request("codeman/refresh", nlohmann::json::object(), [&](const nlohmann::json&) {
        std::lock_guard lock(mutex);
        answered = true;
        changed.notify_all();
    });
    REQUIRE(wait([&] { return answered; }));
    for (int i = 0; i < 100 && refreshes == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(refreshes == 1);
    client->shutdown();
}
