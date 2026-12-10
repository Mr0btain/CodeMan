#include "ui/ColorText.hpp"
#include "ui/FontFiles.hpp"
#include "ui/Keymap.hpp"

#include <filesystem>
#include <fstream>

#include <doctest/doctest.h>

using namespace Rml::Input;

#ifdef __APPLE__
constexpr int mod = KM_META;
#else
constexpr int mod = KM_CTRL;
#endif

TEST_CASE("key chords parse and print")
{
    const auto chord = cm::KeyChord::parse("Mod+Shift+N");
    REQUIRE(chord);
    CHECK(chord->key == KI_N);
    CHECK(chord->modifiers == (mod | KM_SHIFT));
    CHECK(cm::KeyChord::parse("ctrl+f4")->key == KI_F4);
    CHECK(cm::KeyChord::parse("Alt+1")->key == KI_1);
    CHECK(cm::KeyChord::parse("Ctrl+=")->key == KI_OEM_PLUS);
    CHECK_FALSE(cm::KeyChord::parse("Hyper+X"));
    CHECK_FALSE(cm::KeyChord::parse("Ctrl+Nope"));
    CHECK(cm::KeyChord::parse("Ctrl+Alt+Shift+S")->text() == "Ctrl+Alt+Shift+S");
}

TEST_CASE("the keymap finds commands, skips passive bindings and takes overrides")
{
    cm::Keymap keymap = cm::Keymap::defaults();
    CHECK(keymap.commandFor({KI_S, mod}) == "file.save");
    CHECK(keymap.commandFor({KI_C, mod}) == "edit.copy");
    CHECK(keymap.commandFor({KI_TAB, 0}).empty()); // passive: only shown, the editor indents
    CHECK(keymap.shortcutText("edit.indent") == "Tab");
    CHECK(keymap.commandFor({KI_F, mod | KM_SHIFT}) == "find.inFiles");
    CHECK(keymap.commandFor({KI_N, mod | KM_SHIFT}) == "navigate.gotoFile");

    keymap.applyOverrides({{"file.save", "Alt+S"}, {"navigate.gotoFile", ""}});
    CHECK(keymap.commandFor({KI_S, mod}).empty());
    CHECK(keymap.commandFor({KI_S, KM_ALT}) == "file.save");
    CHECK(keymap.commandFor({KI_N, mod | KM_SHIFT}).empty());
    CHECK(keymap.shortcutText("navigate.gotoFile").empty());

    // An override on keys another command has wins
    keymap.applyOverrides({{"app.settings", "Alt+S"}});
    CHECK(keymap.commandFor({KI_S, KM_ALT}) == "app.settings");
}

TEST_CASE("double Shift needs two taps, not a held key")
{
    cm::Keymap keymap;
    const cm::KeyChord shift{KI_LSHIFT, KM_SHIFT};
    CHECK_FALSE(keymap.doubleShift(shift));
    CHECK_FALSE(keymap.doubleShift(shift)); // held: a repeat
    CHECK_FALSE(keymap.doubleShift(shift));
    keymap.keyUp(shift);
    CHECK(keymap.doubleShift(shift)); // second tap

    keymap.keyUp(shift);
    CHECK_FALSE(keymap.doubleShift(shift));
    keymap.keyUp(shift);
    CHECK_FALSE(keymap.doubleShift({KI_A, KM_SHIFT})); // something in between
    CHECK_FALSE(keymap.doubleShift(shift));
}

TEST_CASE("colors and fonts named in settings")
{
    using cm::parseHexColor;
    CHECK(parseHexColor("#fff") == tmui::Color{255, 255, 255, 255});
    CHECK(parseHexColor("#7cc4ff") == tmui::Color{0x7c, 0xc4, 0xff, 255});
    CHECK(parseHexColor("#7cc4ff80") == tmui::Color{0x7c, 0xc4, 0xff, 0x80});
    CHECK_FALSE(parseHexColor("grey"));
    CHECK_FALSE(parseHexColor("#12345"));
    CHECK_FALSE(parseHexColor("#ggg"));

    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "codeman-font-test";
    fs::remove_all(folder);
    fs::create_directories(folder / "sub");
    auto touch = [](const fs::path& p) { std::ofstream(p) << "x"; };
    touch(folder / "FiraCode-Bold.ttf");
    touch(folder / "sub/FiraCode-Regular.ttf");
    touch(folder / "consola.ttf");
    touch(folder / "DejaVuSansMono.ttf");
    touch(folder / "notes.txt");
    CHECK(cm::findFontFile("Fira Code", {folder}).filename() == "FiraCode-Regular.ttf");
    CHECK(cm::findFontFile("DejaVu Sans Mono", {folder}).filename() == "DejaVuSansMono.ttf");
    CHECK(cm::findFontFile("Consolas", {folder}).filename() == "consola.ttf");
    CHECK(cm::findFontFile("Nope", {folder}).empty());
    CHECK(cm::findFontFile("", {folder}).empty());
    fs::remove_all(folder);
}
