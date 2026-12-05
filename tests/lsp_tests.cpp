#include "lsp/LspClient.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
