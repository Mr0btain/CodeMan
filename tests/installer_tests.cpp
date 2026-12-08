#include "core/Process.hpp"
#include "core/Zip.hpp"
#include "ext/Installer.hpp"
#include "ext/Packs.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;

namespace {

const char* const helloManifest = R"({ "id": "hello", "name": "Hello", "version": "1.0", "main": "hello.wasm",
                                       "permissions": ["process"] })";

std::vector<std::string> ids(const fs::path& extensions)
{
    std::vector<std::string> out;
    for (const cm::InstalledPack& p : cm::listInstalled(extensions))
        out.push_back(p.id);
    return out;
}

/** Everything in [dir], hidden folders included */
std::size_t entries(const fs::path& dir)
{
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(dir))
        ++n;
    return n;
}

} // namespace

TEST_CASE("where to install from: a folder, a .cmx archive, or an https or ssh git URL")
{
    TempDir dir;
    dir.write("pack/codeman-extension.json", "{}");
    dir.write("pack.cmx", "");
    dir.write("notes.txt", "");
    std::string error;
    CHECK(cm::originOf((dir.path / "pack").string(), error)->kind == "folder");
    CHECK(cm::originOf("  " + (dir.path / "pack.cmx").string() + "\n", error)->kind == "archive");
    CHECK(cm::originOf("https://example.com/me/pack.git", error)->kind == "git");
    CHECK(cm::originOf("ssh://git@example.com/me/pack.git", error)->kind == "git");
    CHECK(cm::originOf("https://example.com/me/pack@v2.git", error)->kind == "git");
    CHECK(cm::originOf("git@example.com:me/pack.git", error)->kind == "git");
    // Not git's other transports, or ones that aren't encrypted, or what git would read as an option
    for (const std::string bad : {"file:///tmp/x", "http://example.com/x.git", "ext::sh -c touch% /tmp/pwned",
                                  "https://-oProxyCommand=x/y", "ssh://-oProxyCommand=x/y", "-u@host:x", "relative/path",
                                  "", "https://example.com/a\nb",
                                  "https://user:secret@example.com/a.git", "https://token@example.com/a.git",
                                  "ssh://git:secret@example.com/a.git"}) {
        INFO(bad);
        CHECK_FALSE(cm::originOf(bad, error));
    }
    CHECK_FALSE(cm::originOf((dir.path / "notes.txt").string(), error));
    CHECK(error == "that file isn't a .cmx archive");
    CHECK_FALSE(cm::originOf((dir.path / "nothing").string(), error));
}

TEST_CASE("installing a pack from a folder: staged, checked, then put in place, with where it came from")
{
    TempDir dir;
    const fs::path extensions = dir.path / "extensions";
    dir.write("src/hello/codeman-extension.json", helloManifest);
    dir.write("src/hello/hello.wasm", "wasm");
    dir.write("src/hello/.git/HEAD", "ref");
    std::string error;
    const auto origin = cm::originOf((dir.path / "src/hello").string(), error);
    REQUIRE(origin);
    auto staged = cm::stage(*origin, extensions, error);
    REQUIRE_MESSAGE(staged, error);
    CHECK(staged->id == "hello");
    CHECK(staged->name == "Hello");
    CHECK(staged->version == "1.0");
    CHECK(staged->code);
    CHECK(staged->permissions == std::vector<std::string>{"process"});
    CHECK(staged->native.empty());
    CHECK_FALSE(staged->needsRestart);
    // Not yet a pack the registry would load: it's in a hidden folder
    CHECK(ids(extensions).empty());
    CHECK_FALSE(cm::installedFolder(extensions, "hello"));

    const auto folder = cm::commit(*staged, extensions, error);
    REQUIRE_MESSAGE(folder, error);
    CHECK(*folder == extensions / "hello");
    CHECK(readAll(*folder / "hello.wasm") == "wasm");
    CHECK_FALSE(fs::exists(*folder / ".git"));
    CHECK(entries(extensions) == 1); // nothing left from staging
    const auto installed = cm::listInstalled(extensions);
    REQUIRE(installed.size() == 1);
    CHECK(installed[0].version == "1.0");
    REQUIRE(installed[0].origin);
    CHECK(installed[0].origin->kind == "folder");
    CHECK(installed[0].origin->location == fs::weakly_canonical(dir.path / "src/hello").string());

    // The registry loads it, and not a hidden folder beside it
    dir.write("extensions/.staging-0123/pack/codeman-extension.json", R"({ "id": "half" })");
    cm::PackRegistry packs;
    packs.addFolder(extensions);
    REQUIRE(packs.packs().size() == 1);
    CHECK(packs.packs()[0].id == "hello");
    cm::cleanUp(extensions);
    CHECK(entries(extensions) == 1);
}

TEST_CASE("installing again replaces the pack, wherever it is and whatever its folder is called")
{
    TempDir dir;
    const fs::path extensions = dir.path / "extensions";
    // Put there by hand, in a folder of another name
    dir.write("extensions/my-hello/codeman-extension.json", helloManifest);
    dir.write("extensions/my-hello/hello.wasm", "old");
    dir.write("extensions/my-hello/stale.txt", "");
    dir.write("new/codeman-extension.json", R"({ "id": "hello", "version": "2.0", "main": "hello.wasm" })");
    dir.write("new/hello.wasm", "new");
    std::string error;
    CHECK(cm::installedFolder(extensions, "hello") == extensions / "my-hello");
    auto staged = cm::stage(*cm::originOf((dir.path / "new").string(), error), extensions, error);
    REQUIRE_MESSAGE(staged, error);
    const auto folder = cm::commit(*staged, extensions, error);
    REQUIRE_MESSAGE(folder, error);
    CHECK(*folder == extensions / "my-hello");
    CHECK(readAll(*folder / "hello.wasm") == "new");
    CHECK_FALSE(fs::exists(*folder / "stale.txt"));
    CHECK(entries(extensions) == 1);

    // And out
    CHECK(cm::uninstall(extensions, "hello", error));
    CHECK(entries(extensions) == 0);
    CHECK_FALSE(cm::uninstall(extensions, "hello", error));
}

TEST_CASE("installing from a .cmx archive, with the pack at its top or in its one folder")
{
    TempDir dir;
    const fs::path extensions = dir.path / "extensions";
    REQUIRE(cm::writeZip(dir.path / "flat.cmx", {{"codeman-extension.json", R"({ "id": "flat" })"}}));
    REQUIRE(cm::writeZip(dir.path / "nested.cmx", {{"nested-1.0/codeman-extension.json",
                                                    R"({ "id": "nested", "languages": [{ "id": "n", "grammar": { "library": "n.so" } }],
                                                         "languageServers": [{ "id": "nls", "name": "Nested LS" }] })"},
                                                   {"nested-1.0/n.so", "elf"}}));
    std::string error;
    auto flat = cm::stage(*cm::originOf((dir.path / "flat.cmx").string(), error), extensions, error);
    REQUIRE_MESSAGE(flat, error);
    CHECK(flat->id == "flat");
    CHECK_FALSE(flat->code);
    REQUIRE(cm::commit(*flat, extensions, error));

    auto nested = cm::stage(*cm::originOf((dir.path / "nested.cmx").string(), error), extensions, error);
    REQUIRE_MESSAGE(nested, error);
    CHECK(nested->id == "nested");
    CHECK(nested->needsRestart);
    // What it runs outside the sandbox is said before it's installed
    CHECK(nested->native == std::vector<std::string>{"a grammar library (n.so)", "the language server Nested LS"});
    cm::discard(*nested);
    CHECK(ids(extensions) == std::vector<std::string>{"flat"});
    CHECK(entries(extensions) == 1);
}

TEST_CASE("what can't be installed is said, and leaves nothing behind")
{
    TempDir dir;
    const fs::path extensions = dir.path / "extensions";
    std::string error;
    auto fails = [&](const std::string& source, const cm::InstallLimits& limits = {}) {
        const auto origin = cm::originOf(source, error);
        if (!origin)
            return true;
        const auto staged = cm::stage(*origin, extensions, error, nullptr, limits);
        CHECK(entries(extensions) == 0);
        return !staged;
    };
    dir.write("empty/readme.md", "");
    CHECK(fails((dir.path / "empty").string()));
    CHECK(error == "there's no codeman-extension.json in it");

    dir.write("badjson/codeman-extension.json", "{ nope");
    CHECK(fails((dir.path / "badjson").string()));
    CHECK(error.find("isn't valid JSON") != std::string::npos);

    dir.write("badid/codeman-extension.json", R"({ "id": "../../evil" })");
    CHECK(fails((dir.path / "badid").string()));
    CHECK(error.find("isn't one") != std::string::npos);

    dir.write("nomain/codeman-extension.json", R"({ "id": "nomain", "main": "gone.wasm" })");
    CHECK(fails((dir.path / "nomain").string()));
    CHECK(error == "its \"main\", gone.wasm, isn't there");

    dir.write("outside/codeman-extension.json", R"({ "id": "outside", "main": "../x.wasm" })");
    CHECK(fails((dir.path / "outside").string()));

    dir.write("perm/codeman-extension.json", R"({ "id": "perm", "permissions": ["root"] })");
    CHECK(fails((dir.path / "perm").string()));
    CHECK(error == "it asks for a permission there isn't: root");

#ifndef _WIN32
    dir.write("linked/codeman-extension.json", R"({ "id": "linked" })");
    fs::create_symlink("/etc/passwd", dir.path / "linked/passwd");
    CHECK(fails((dir.path / "linked").string()));
    CHECK(error == "it holds a symbolic link: passwd");
#endif

    dir.write("big/codeman-extension.json", R"({ "id": "big" })");
    dir.write("big/data.bin", std::string(4096, 'x'));
    CHECK(fails((dir.path / "big").string(), {.bytes = 1024}));
    CHECK(error == "it's more than 0 MB");
    CHECK(fails((dir.path / "big").string(), {.files = 1}));
    CHECK(error == "it holds more than 1 files");

    // An archive that unpacks to more than the limit, or holds too many files, stops before it's written
    REQUIRE(cm::writeZip(dir.path / "bomb.cmx",
                         {{"codeman-extension.json", R"({ "id": "bomb" })"}, {"zeros", std::string(1 << 20, '\0')}}));
    CHECK(fails((dir.path / "bomb.cmx").string(), {.bytes = 64 * 1024}));
    CHECK(error == "it unpacks to more than 0 MB");
    CHECK(fails((dir.path / "bomb.cmx").string(), {.files = 1}));
    CHECK(error == "it holds more than 1 files");

    // A git URL nothing answers at
    if (!cm::findOnPath("git").empty()) {
        CHECK(fails("https://127.0.0.1:9/nothing.git"));
        CHECK(error.find("git clone failed") == 0);
    }

    // The extensions folder itself, or a pack in it
    dir.write("extensions/inside/codeman-extension.json", R"({ "id": "inside" })");
    CHECK_FALSE(cm::stage(*cm::originOf((extensions / "inside").string(), error), extensions, error));
    CHECK(error == "it's in the extensions folder already");
    CHECK_FALSE(cm::stage(*cm::originOf(dir.path.string(), error), extensions, error));
    CHECK(error == "it's in the extensions folder already");

}

TEST_CASE("a pack's folder can be removed when its manifest can't be read, but only one in the extensions folder")
{
    TempDir dir;
    const fs::path extensions = dir.path / "extensions";
    dir.write("extensions/broken/codeman-extension.json", "{ nope");
    dir.write("elsewhere/codeman-extension.json", "{}");
    const auto installed = cm::listInstalled(extensions);
    REQUIRE(installed.size() == 1);
    CHECK(installed[0].id.empty());
    CHECK(installed[0].name == "broken");
    std::string error;
    CHECK_FALSE(cm::uninstallFolder(extensions, dir.path / "elsewhere", error));
    CHECK_FALSE(cm::uninstallFolder(extensions, extensions / "..", error));
    CHECK(fs::exists(dir.path / "elsewhere"));
    CHECK(cm::uninstallFolder(extensions, extensions / "broken", error));
    CHECK(entries(extensions) == 0);
}

TEST_CASE("a code extension loads and goes while CodeMan runs; one with languages waits for a restart")
{
    TempDir dir;
    dir.write("ext/code/codeman-extension.json", R"({ "id": "code", "version": "1", "main": "c.wasm" })");
    dir.write("ext/code/c.wasm", "");
    dir.write("ext/lang/codeman-extension.json", R"({ "id": "lang", "languages": [{ "id": "lang", "extensions": [".lang"] }] })");
    cm::PackRegistry packs;
    REQUIRE(packs.addPackFolder(dir.path / "ext/code"));
    CHECK(packs.packs().back().version == "1");
    CHECK_FALSE(packs.packs().back().needsRestart);
    // Again, updated: replaced, not doubled
    dir.write("ext/code/codeman-extension.json", R"({ "id": "code", "version": "2", "main": "c.wasm" })");
    REQUIRE(packs.addPackFolder(dir.path / "ext/code"));
    REQUIRE(packs.packs().size() == 1);
    CHECK(packs.packs()[0].version == "2");
    CHECK_FALSE(packs.addPackFolder(dir.path / "ext/lang"));
    CHECK(packs.problems((dir.path / "ext/lang").string()).size() == 1);
    CHECK(packs.removeCodePack("code"));
    CHECK(packs.packs().empty());

    // Loaded at the start, a language pack stays
    packs.addFolder(dir.path / "ext");
    const auto lang = std::find_if(packs.packs().begin(), packs.packs().end(), [](const cm::PackInfo& p) { return p.id == "lang"; });
    REQUIRE(lang != packs.packs().end());
    CHECK(lang->needsRestart);
    CHECK_FALSE(packs.removeCodePack("lang"));

    // A pack that fails is known by its folder
    dir.write("ext2/bad/codeman-extension.json", "{ nope");
    packs.addFolder(dir.path / "ext2");
    CHECK(packs.failedSources() == std::vector<std::string>{(dir.path / "ext2/bad").string()});
}
