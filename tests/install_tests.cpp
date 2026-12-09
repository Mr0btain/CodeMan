#include "core/Sha256.hpp"
#include "core/Process.hpp"
#include "core/Settings.hpp"
#include "core/Zip.hpp"
#include "dap/Debugger.hpp"
#include "ext/Packs.hpp"
#include "ext/ServerInstall.hpp"
#include "lsp/LspClient.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

#include <fstream>
#include <sstream>
#include <tuple>

namespace fs = std::filesystem;

namespace {

std::string sha(const std::string& text)
{
    cm::Sha256 hash;
    hash.update(text);
    return hash.hex();
}

std::string contentsOf(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

} // namespace

TEST_CASE("SHA-256 gives the standard digests")
{
    CHECK(sha("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // A million a's, fed in uneven pieces
    cm::Sha256 hash;
    const std::string piece(997, 'a');
    std::size_t fed = 0;
    while (fed < 1000000) {
        const std::size_t n = std::min(piece.size(), 1000000 - fed);
        hash.update(piece.data(), n);
        fed += n;
    }
    CHECK(hash.hex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    TempDir dir;
    CHECK(cm::sha256File(dir.write("f.txt", "abc")) == sha("abc"));
    CHECK(!cm::sha256File(dir.path / "missing"));
}

TEST_CASE("zip entry names must stay inside their folder")
{
    CHECK(cm::safeZipName("clangd_23/bin/clangd"));
    CHECK(cm::safeZipName("lib/clang/"));
    CHECK(cm::safeZipName("a..b/c"));
    CHECK_FALSE(cm::safeZipName(""));
    CHECK_FALSE(cm::safeZipName("/etc/passwd"));
    CHECK_FALSE(cm::safeZipName("../evil"));
    CHECK_FALSE(cm::safeZipName("a/../../evil"));
    CHECK_FALSE(cm::safeZipName("a\\..\\evil"));
    CHECK_FALSE(cm::safeZipName("C:/Windows/evil"));
    CHECK_FALSE(cm::safeZipName("a//b"));
}

TEST_CASE("zips extract, and one reaching outside its folder writes nothing")
{
    TempDir dir;
    REQUIRE(cm::writeZip(dir.path / "ok.zip", {{"top/", ""}, {"top/bin/tool", "#!/bin/sh\n"}, {"top/readme", "hi"}}));
    std::string error;
    REQUIRE(cm::extractZip(dir.path / "ok.zip", dir.path / "out", error));
    CHECK(contentsOf(dir.path / "out/top/readme") == "hi");
    CHECK(fs::is_regular_file(dir.path / "out/top/bin/tool"));

    // miniz writes such names; extracting refuses the archive before writing any of it
    REQUIRE(cm::writeZip(dir.path / "evil.zip", {{"fine.txt", "x"}, {"../evil.txt", "x"}}));
    {
        CHECK_FALSE(cm::extractZip(dir.path / "evil.zip", dir.path / "out2", error));
        CHECK(error.find("outside") != std::string::npos);
        CHECK_FALSE(fs::exists(dir.path / "evil.txt"));
        CHECK_FALSE(fs::exists(dir.path / "out2/fine.txt"));
    }
    dir.write("not.zip", "plain text");
    CHECK_FALSE(cm::extractZip(dir.path / "not.zip", dir.path / "out3", error));
}

TEST_CASE("a server's download is checked, extracted and found")
{
    TempDir dir;
    const fs::path archive = dir.path / "tool-1.0.zip";
    REQUIRE(cm::writeZip(archive, {{"tool-1.0/bin/tool", "#!/bin/sh\nexit 0\n"}, {"tool-1.0/lib/data", "d"}}));
    const std::string sum = *cm::sha256File(archive);

    cm::LanguageServerDef def;
    def.id = "tool";
    def.name = "Tool";
    def.command = {"codeman-no-such-tool"};
    def.download = cm::LanguageServerDef::Download{"1.0", "tool-1.0/bin/tool", cm::LspClient::fileUri(archive.string()),
                                                   sum, fs::file_size(archive)};
    cm::setServerInstallRoot(dir.path / "servers");
    CHECK(cm::installedServerProgram(def).empty());

    std::atomic<bool> cancel{false};
    bool extracting = false;
    const cm::InstallResult result =
        cm::installServer(def, [&](const cm::InstallProgress& p) { extracting = extracting || p.extracting; }, cancel);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(extracting);
#ifdef _WIN32
    const fs::path program = dir.path / "servers/tool/1.0/tool-1.0/bin/tool.exe";
#else
    const fs::path program = dir.path / "servers/tool/1.0/tool-1.0/bin/tool";
#endif
    CHECK(fs::path(result.program) == program);
    CHECK(contentsOf(dir.path / "servers/tool/1.0/tool-1.0/lib/data") == "d");
#ifndef _WIN32
    CHECK((fs::status(program).permissions() & fs::perms::owner_exec) != fs::perms::none);
    // Found where nothing else has it
    CHECK(cm::findServerProgram(def) == program.string());
#endif
    CHECK(!fs::exists(dir.path / "servers/tool/1.0.zip.part"));
    CHECK(!fs::exists(dir.path / "servers/tool/1.0.partial"));

    // A checksum that doesn't match leaves nothing behind
    cm::LanguageServerDef other = def;
    other.id = "other";
    other.download->sha256 = std::string(64, '0');
    const cm::InstallResult bad = cm::installServer(other, {}, cancel);
    CHECK_FALSE(bad.ok);
    CHECK(bad.error.find("checksum") != std::string::npos);
    CHECK(fs::is_empty(dir.path / "servers/other"));

    // A missing file fails too
    other.download->url = cm::LspClient::fileUri((dir.path / "gone.zip").string());
    CHECK_FALSE(cm::installServer(other, {}, cancel).ok);
    cm::setServerInstallRoot({});
}

TEST_CASE("a pack's download entry is checked")
{
    TempDir dir;
    const std::string platform = cm::platformKeys().back(); // "linux", "macos" or "windows"
    auto manifest = [&](const std::string& id, const std::string& download) {
        dir.write(id + "/codeman-extension.json",
                  R"({ "id": ")" + id + R"(", "name": "x", "version": "1",
                       "languageServers": [{ "id": ")" + id + R"(-ls", "command": ["x"], "download": )" + download + "}]}");
    };
    const std::string sum(64, 'a');
    manifest("good", R"({ "version": "2.0", "program": "x-2/bin/x",
                         "files": { ")" + platform + R"(": { "url": "https://example.com/x.zip", "sha256": ")" + sum +
                         R"(", "size": 10 } } })");
    manifest("elsewhere", R"({ "version": "2.0", "program": "x/bin/x", "files": { "plan9": { "url": "https://e/x.zip", "sha256": ")" + sum + R"(" } } })");
    manifest("http", R"({ "version": "2.0", "program": "x/bin/x", "files": { ")" + platform + R"(": { "url": "http://e/x.zip", "sha256": ")" + sum + R"(" } } })");
    manifest("escape", R"({ "version": "2.0", "program": "../../bin/sh", "files": {} })");
    manifest("version", R"({ "version": "../2", "program": "x/bin/x", "files": {} })");
    cm::PackRegistry packs;
    packs.addFolder(dir.path);

    const cm::LanguageServerDef* good = packs.server("good-ls");
    REQUIRE(good);
    REQUIRE(good->download);
    CHECK(good->download->version == "2.0");
    CHECK(good->download->size == 10);
    CHECK_FALSE(packs.server("elsewhere-ls")->download); // no build for this platform, and that's fine
    CHECK_FALSE(packs.server("http-ls")->download);
    CHECK_FALSE(packs.server("escape-ls")->download);
    CHECK_FALSE(packs.server("version-ls")->download);
    std::string errors;
    for (const std::string& e : packs.errors())
        errors += e + "\n";
    CHECK(errors.find("http-ls's download for") != std::string::npos);
    CHECK(errors.find("escape-ls's download needs a \"program\"") != std::string::npos);
    CHECK(errors.find("version-ls's download needs a \"version\"") != std::string::npos);
    CHECK(errors.find("elsewhere") == std::string::npos);
}

TEST_CASE("a debug adapter's download: from a pack, installed and found")
{
    TempDir dir;
    // Laid out as CodeLLDB's is: the adapter, and its LLDB beside it
#if defined(_WIN32)
    const std::string library = "extension/lldb/bin/liblldb.dll";
#elif defined(__APPLE__)
    const std::string library = "extension/lldb/lib/liblldb.dylib";
#else
    const std::string library = "extension/lldb/lib/liblldb.so";
#endif
    const fs::path archive = dir.path / "codelldb.vsix";
    REQUIRE(cm::writeZip(archive, {{"extension/adapter/codelldb", "#!/bin/sh\nexit 0\n"}, {library, "lib"}}));
    nlohmann::json files = nlohmann::json::object();
    files[cm::platformKeys().front()] = {{"url", cm::LspClient::fileUri(archive.string())},
                                         {"sha256", *cm::sha256File(archive)},
                                         {"size", fs::file_size(archive)}};
    const nlohmann::json manifest = {
        {"id", "dbg"},
        {"name", "Debugging"},
        {"version", "1.0.0"},
        {"debugAdapters",
         {{{"id", "codelldb"},
           {"name", "CodeLLDB"},
           {"languages", {"cpp"}},
           {"download", {{"version", "1.12.3"}, {"program", "extension/adapter/codelldb"}, {"files", files}}}},
          {{"id", "broken"}, {"download", {{"version", "1"}, {"program", "x"}, {"files", {{cm::platformKeys().front(), {{"url", "http://x"}}}}}}}}}}};
    cm::PackRegistry registry;
    registry.addPack(manifest.dump(), [](const std::string&) { return std::nullopt; }, "test");
    const cm::DebugAdapterDef* def = registry.debugAdapter("codelldb");
    REQUIRE(def);
    CHECK(def->name == "CodeLLDB");
    CHECK(def->pack == "dbg");
    REQUIRE(def->download);
    CHECK(def->download->version == "1.12.3");
    // An http URL is refused, and said so
    CHECK(registry.debugAdapter("broken"));
    CHECK_FALSE(registry.debugAdapter("broken")->download);
    REQUIRE_FALSE(registry.errors().empty());
    CHECK(registry.errors().back().find("debug adapter broken's download") != std::string::npos);

    cm::setServerInstallRoot(dir.path / "servers");
    CHECK(cm::installedProgram(def->id, def->download).empty());
    std::atomic<bool> cancel{false};
    const cm::InstallResult result = cm::installDownload(def->name, def->id, def->download, {}, cancel);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(cm::installedProgram(def->id, def->download) == result.program);
    CHECK(fs::path(result.program).parent_path() == dir.path / "servers/codelldb/1.12.3/extension/adapter");

    // The debugger finds it when asked for codelldb, and starts it with its own LLDB
    const std::optional<cm::DebugAdapter> found =
        cm::findDebugAdapter("codelldb", "", cm::DebugToolchain::Gcc, result.program);
    REQUIRE(found);
    CHECK(found->kind == cm::DebugAdapter::Kind::CodeLldb);
    CHECK(found->id == "codelldb");
    REQUIRE(found->command.size() == 3);
    CHECK(found->command[1] == "--liblldb");
    CHECK(fs::path(found->command[2]) == dir.path / "servers/codelldb/1.12.3" / library);

    // A copy shipped with the app (the full installer's) wins over a download, and only the pinned version counts
    const fs::path bundled = dir.path / "app/tools/codelldb/1.12.3/extension/adapter";
    fs::create_directories(bundled);
    cm::writeFileAtomically(bundled / ("codelldb" + std::string(fs::path(result.program).extension().string())), "x");
    fs::create_directories(dir.path / "app/tools/codelldb/1.0.0/extension/adapter");
    cm::setBundledToolsRoot(dir.path / "app/tools");
    CHECK(fs::path(cm::installedProgram(def->id, def->download)).parent_path() == bundled);
    fs::remove_all(dir.path / "app/tools/codelldb/1.12.3");
    CHECK(cm::installedProgram(def->id, def->download) == result.program);
    cm::setBundledToolsRoot({});
    CHECK(cm::defaultBundledToolsRoot("/opt/codeman") == fs::path("/opt/codeman/tools"));
#if !defined(__APPLE__) && !defined(_WIN32)
    CHECK(cm::defaultBundledToolsRoot("/opt/codeman/bin") == fs::path("/opt/codeman/lib/codeman/tools"));
#endif
#ifdef __APPLE__
    CHECK(cm::defaultBundledToolsRoot("/Applications/CodeMan.app/Contents/MacOS") ==
          fs::path("/Applications/CodeMan.app/Contents/Resources/tools"));
#endif
    CHECK_FALSE(cm::executableFolder().empty());
}

TEST_CASE("the cpp pack offers CodeLLDB")
{
    const cm::DebugAdapterDef* def = cm::packRegistry().debugAdapter("codelldb");
    REQUIRE(def);
#if (defined(__linux__) || defined(__APPLE__) || defined(_WIN32)) && (defined(__x86_64__) || defined(_M_X64))
    REQUIRE(def->download);
#elif (defined(__linux__) || defined(__APPLE__)) && defined(__aarch64__)
    REQUIRE(def->download);
#endif
    if (def->download) {
        CHECK(def->download->version == "1.12.3");
        CHECK(def->download->url.rfind("https://github.com/vadimcn/codelldb/releases/download/v1.12.3/", 0) == 0);
        CHECK(def->download->size > 40'000'000);
    }
}

TEST_CASE("the java pack offers Gradle and Maven, for builds with no wrapper")
{
    for (const auto& [id, version, program] : {std::tuple{"gradle", "9.9.3", "gradle-9.9.3/bin/gradle"},
                                               std::tuple{"maven", "3.9.16", "apache-maven-3.9.16/bin/mvn"}}) {
        const cm::BuildToolDef* tool = cm::packRegistry().buildTool(id);
        REQUIRE(tool);
        CHECK(tool->pack == "java");
        REQUIRE(tool->download);
        CHECK(tool->download->version == version);
        CHECK(tool->download->url.rfind("https://", 0) == 0);
        CHECK(tool->download->sha256.size() == 64);
#ifdef _WIN32
        CHECK(tool->download->program == std::string(program) + (std::string(id) == "gradle" ? ".bat" : ".cmd"));
#else
        CHECK(tool->download->program == program);
#endif
    }
    CHECK(cm::packRegistry().buildTools().size() >= 2);
}

TEST_CASE("a pack's build tools: a download each, with a Windows script of their own")
{
    const nlohmann::json manifest = {
        {"id", "tools"},
        {"buildTools",
         {{{"id", "make2"},
           {"name", "Make 2"},
           {"download",
            {{"version", "2.0"},
             {"program", "make-2/bin/make"},
             {"windowsProgram", "make-2/bin/make.cmd"},
             {"files", {{"any", {{"url", "https://example.com/make.zip"}, {"sha256", std::string(64, 'a')}}}}}}}},
          {{"id", "bad"}, {"download", {{"version", "1"}, {"program", "x"}, {"windowsProgram", "../x"}, {"files", nlohmann::json::object()}}}},
          {{"name", "no id"}}}}};
    cm::PackRegistry registry;
    REQUIRE(registry.addPack(manifest.dump(), [](const std::string&) { return std::nullopt; }, "test"));
    const cm::BuildToolDef* tool = registry.buildTool("make2");
    REQUIRE(tool);
    CHECK(tool->name == "Make 2");
    REQUIRE(tool->download);
#ifdef _WIN32
    CHECK(tool->download->program == "make-2/bin/make.cmd");
#else
    CHECK(tool->download->program == "make-2/bin/make");
#endif
    REQUIRE(registry.buildTool("bad"));
    CHECK_FALSE(registry.buildTool("bad")->download);
    CHECK(registry.errors().size() == 2);
    CHECK(registry.packs().back().needsRestart);
}
