#include "Keymap.hpp"

#include <RmlUi/Core/Event.h>

#include <algorithm>
#include <cctype>

namespace cm {

using namespace Rml::Input;

namespace {

#ifdef __APPLE__
constexpr int modKey = KM_META;
#else
constexpr int modKey = KM_CTRL;
#endif

struct KeyName {
    const char* name;
    int key;
};

/** Names for keys that aren't a letter or digit */
const KeyName keyNames[] = {
    {"F1", KI_F1},       {"F2", KI_F2},        {"F3", KI_F3},       {"F4", KI_F4},         {"F5", KI_F5},
    {"F6", KI_F6},       {"F7", KI_F7},        {"F8", KI_F8},       {"F9", KI_F9},         {"F10", KI_F10},
    {"F11", KI_F11},     {"F12", KI_F12},      {"Enter", KI_RETURN}, {"Escape", KI_ESCAPE}, {"Esc", KI_ESCAPE},
    {"Tab", KI_TAB},     {"Space", KI_SPACE},  {"Backspace", KI_BACK}, {"Delete", KI_DELETE}, {"Insert", KI_INSERT},
    {"Home", KI_HOME},   {"End", KI_END},      {"PageUp", KI_PRIOR}, {"PageDown", KI_NEXT}, {"Left", KI_LEFT},
    {"Right", KI_RIGHT}, {"Up", KI_UP},        {"Down", KI_DOWN},   {",", KI_OEM_COMMA},   {".", KI_OEM_PERIOD},
    {"/", KI_OEM_2},     {";", KI_OEM_1},      {"[", KI_OEM_4},     {"]", KI_OEM_6},       {"-", KI_OEM_MINUS},
    {"=", KI_OEM_PLUS},  {"`", KI_OEM_3},      {"'", KI_OEM_7},     {"\\", KI_OEM_5},
};

bool equalsIgnoringCase(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

std::optional<int> parseKey(std::string_view name)
{
    if (name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0])))
        return KI_A + (std::toupper(static_cast<unsigned char>(name[0])) - 'A');
    if (name.size() == 1 && std::isdigit(static_cast<unsigned char>(name[0])))
        return KI_0 + (name[0] - '0');
    for (const KeyName& k : keyNames)
        if (equalsIgnoringCase(name, k.name))
            return k.key;
    return std::nullopt;
}

std::string keyText(int key)
{
    if (key >= KI_A && key <= KI_Z)
        return std::string(1, char('A' + (key - KI_A)));
    if (key >= KI_0 && key <= KI_9)
        return std::string(1, char('0' + (key - KI_0)));
    for (const KeyName& k : keyNames)
        if (k.key == key)
            return k.name;
    return "?";
}

/** Only these modifiers count; lock keys don't */
constexpr int modifierMask = KM_CTRL | KM_SHIFT | KM_ALT | KM_META;

} // namespace

std::optional<KeyChord> KeyChord::parse(std::string_view text)
{
    KeyChord chord;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t plus = text.find('+', start);
        // "Ctrl+=" or a lone "+": the last part may itself be a plus
        if (plus == start && plus + 1 == text.size())
            plus = std::string_view::npos;
        std::string_view part = text.substr(start, plus == std::string_view::npos ? std::string_view::npos : plus - start);
        while (!part.empty() && part.front() == ' ')
            part.remove_prefix(1);
        while (!part.empty() && part.back() == ' ')
            part.remove_suffix(1);
        if (plus == std::string_view::npos) {
            const auto key = parseKey(part);
            if (!key)
                return std::nullopt;
            chord.key = *key;
            return chord;
        }
        if (equalsIgnoringCase(part, "Mod"))
            chord.modifiers |= modKey;
        else if (equalsIgnoringCase(part, "Ctrl") || equalsIgnoringCase(part, "Control"))
            chord.modifiers |= KM_CTRL;
        else if (equalsIgnoringCase(part, "Shift"))
            chord.modifiers |= KM_SHIFT;
        else if (equalsIgnoringCase(part, "Alt") || equalsIgnoringCase(part, "Option"))
            chord.modifiers |= KM_ALT;
        else if (equalsIgnoringCase(part, "Cmd") || equalsIgnoringCase(part, "Meta") || equalsIgnoringCase(part, "Super"))
            chord.modifiers |= KM_META;
        else
            return std::nullopt;
        start = plus + 1;
    }
    return std::nullopt;
}

std::string KeyChord::text() const
{
    std::string out;
    if (modifiers & KM_CTRL)
        out += "Ctrl+";
    if (modifiers & KM_ALT)
        out += "Alt+";
    if (modifiers & KM_SHIFT)
        out += "Shift+";
    if (modifiers & KM_META) {
#ifdef __APPLE__
        out += "Cmd+";
#else
        out += "Meta+";
#endif
    }
    return out + keyText(key);
}

KeyChord KeyChord::fromEvent(const Rml::Event& event)
{
    KeyChord chord;
    chord.key = event.GetParameter<int>("key_identifier", KI_UNKNOWN);
    if (event.GetParameter<int>("ctrl_key", 0))
        chord.modifiers |= KM_CTRL;
    if (event.GetParameter<int>("shift_key", 0))
        chord.modifiers |= KM_SHIFT;
    if (event.GetParameter<int>("alt_key", 0))
        chord.modifiers |= KM_ALT;
    if (event.GetParameter<int>("meta_key", 0))
        chord.modifiers |= KM_META;
    chord.modifiers &= modifierMask;
    return chord;
}

void Keymap::bind(std::string command, std::string_view chord, bool passive)
{
    if (const auto parsed = KeyChord::parse(chord))
        bindings_.push_back({std::move(command), *parsed, passive});
}

Keymap Keymap::defaults()
{
    Keymap keymap;
#ifdef __APPLE__
    constexpr bool mac = true;
#else
    constexpr bool mac = false;
#endif
    // File
    keymap.bind("file.save", "Mod+S");
    keymap.bind("file.saveAll", "Mod+Shift+S");
    keymap.bind("editor.close", "Mod+F4");
    if (mac)
        keymap.bind("editor.close", "Mod+W"); // elsewhere Ctrl+W is Extend Selection, as in IntelliJ
    keymap.bind("app.settings", "Mod+Alt+S");
    // Elsewhere Ctrl+Q is Quick Documentation, and quitting has no key, as in IntelliJ
    if (mac)
        keymap.bind("app.quit", "Mod+Q");

    // Edit: edit.* commands run in the focused editor, before its own keys; text fields keep their own
    keymap.bind("edit.undo", "Mod+Z");
    keymap.bind("edit.redo", "Mod+Shift+Z");
    keymap.bind("edit.cut", "Mod+X");
    keymap.bind("edit.copy", "Mod+C");
    keymap.bind("edit.paste", "Mod+V");
    keymap.bind("edit.selectAll", "Mod+A");
    keymap.bind("edit.duplicate", "Mod+D");
    keymap.bind("edit.deleteLine", mac ? "Mod+Backspace" : "Mod+Y");
    keymap.bind("edit.moveLineUp", "Alt+Shift+Up");
    keymap.bind("edit.moveLineDown", "Alt+Shift+Down");
    keymap.bind("edit.joinLines", mac ? "Ctrl+Shift+J" : "Mod+Shift+J");
    keymap.bind("edit.commentLine", "Mod+/");
    keymap.bind("edit.commentBlock", mac ? "Mod+Alt+/" : "Mod+Shift+/");
    keymap.bind("edit.toggleCase", "Mod+Shift+U");
    keymap.bind("edit.extendSelection", mac ? "Alt+Up" : "Mod+W");
    keymap.bind("edit.shrinkSelection", mac ? "Alt+Down" : "Mod+Shift+W");
    keymap.bind("edit.selectNextOccurrence", mac ? "Ctrl+G" : "Alt+J");
    keymap.bind("edit.unselectOccurrence", mac ? "Ctrl+Shift+G" : "Alt+Shift+J");
    keymap.bind("edit.selectAllOccurrences", mac ? "Ctrl+Mod+G" : "Mod+Alt+Shift+J");
    keymap.bind("edit.addCaretAbove", "Mod+Alt+Up");
    keymap.bind("edit.addCaretBelow", "Mod+Alt+Down");
    keymap.bind("edit.newLineAbove", "Mod+Alt+Enter");
    keymap.bind("edit.matchingBracket", mac ? "Ctrl+M" : "Mod+Shift+M");
    keymap.bind("edit.indent", "Tab", true);
    keymap.bind("edit.unindent", "Shift+Tab", true);

    // Find
    keymap.bind("find.find", "Mod+F");
    keymap.bind("find.replace", "Mod+R");
    keymap.bind("find.next", mac ? "Mod+G" : "F3");
    keymap.bind("find.previous", mac ? "Mod+Shift+G" : "Shift+F3");
    keymap.bind("find.inFiles", "Mod+Shift+F");
    keymap.bind("find.replaceInFiles", "Mod+Shift+R");

    // Navigate
    keymap.bind("navigate.gotoFile", "Mod+Shift+N");
    keymap.bind("navigate.gotoFile", "Mod+P");
    keymap.bind("navigate.findAction", "Mod+Shift+A");
    keymap.bind("navigate.findAction", "Mod+Shift+P");
    keymap.bind("navigate.recentFiles", "Mod+E");
    keymap.bind("navigate.recentLocations", "Mod+Shift+E");
    keymap.bind("navigate.gotoClass", "Mod+N");
    keymap.bind("navigate.gotoSymbol", "Mod+Alt+Shift+N");
    keymap.bind("navigate.gotoLine", mac ? "Mod+L" : "Mod+G");
    keymap.bind("editor.previousTab", "Alt+Left");
    keymap.bind("editor.nextTab", "Alt+Right");
    keymap.bind("project.reveal", "Alt+F1");
    // View
    keymap.bind("view.toggleProject", "Alt+1");
    keymap.bind("view.toggleFind", "Alt+3");
    keymap.bind("view.toggleStructure", "Alt+7");
    keymap.bind("view.toggleProblems", "Alt+6");
    // Code insight
    keymap.bind("navigate.declaration", "Mod+B");
    keymap.bind("code.completion", "Ctrl+Space");
    keymap.bind("refactor.rename", "Shift+F6");
    keymap.bind("navigate.findUsages", "Alt+F7");
    // IntelliJ's keys, Ctrl on macOS too
    keymap.bind("navigate.callHierarchy", "Ctrl+Alt+H");
    keymap.bind("navigate.typeHierarchy", "Ctrl+H");
    keymap.bind("code.reformat", "Mod+Alt+L");
    keymap.bind("code.autoIndent", mac ? "Ctrl+Alt+I" : "Mod+Alt+I");
    keymap.bind("code.showActions", "Alt+Enter");
    keymap.bind("navigate.switchHeaderSource", mac ? "Ctrl+Mod+Up" : "Ctrl+Alt+Home");
    keymap.bind("code.parameterInfo", "Ctrl+Shift+Space");
    keymap.bind("help.quickDocumentation", mac ? "F1" : "Mod+Q");
    keymap.bind("navigate.back", mac ? "Mod+[" : "Ctrl+Alt+Left");
    keymap.bind("navigate.forward", mac ? "Mod+]" : "Ctrl+Alt+Right");
    // Folding
    keymap.bind("editor.collapse", "Mod+-");
    keymap.bind("editor.expand", "Mod+=");
    keymap.bind("editor.collapseAll", "Mod+Shift+-");
    keymap.bind("editor.expandAll", "Mod+Shift+=");
    // Build
    keymap.bind("build.build", "Mod+F9");
    keymap.bind("run.stop", "Mod+F2");
    keymap.bind("run.run", "Shift+F10");
    keymap.bind("view.toggleRun", "Alt+4");
    keymap.bind("view.toggleDebug", "Alt+5");
    keymap.bind("view.toggleTerminal", "Alt+F12");
    keymap.bind("view.toggleCommit", "Alt+0");
    keymap.bind("vcs.commit", "Mod+K");
    keymap.bind("vcs.push", "Mod+Shift+K");
    keymap.bind("vcs.pull", "Mod+T");
    keymap.bind("vcs.branches", "Mod+Shift+`");
    keymap.bind("view.toggleGit", "Alt+9");
    keymap.bind("debug.debug", "Shift+F9");
    keymap.bind("debug.resume", "F9");
    keymap.bind("debug.stepOver", "F8");
    keymap.bind("debug.stepInto", "F7");
    keymap.bind("debug.stepOut", "Shift+F8");
    keymap.bind("debug.toggleBreakpoint", "Mod+F8");
    keymap.bind("debug.editBreakpoint", "Mod+Shift+F8");
    keymap.bind("debug.evaluate", "Alt+F8");
    keymap.bind("debug.runToCursor", "Alt+F9");
    keymap.bind("debug.attach", "Mod+Alt+F5");
    keymap.bind("view.hideToolWindows", "Mod+Shift+F12");
    keymap.bind("view.focusEditor", "Escape");
    return keymap;
}

void Keymap::applyOverrides(const nlohmann::json& overrides)
{
    if (!overrides.is_object())
        return;
    for (const auto& [command, value] : overrides.items()) {
        std::vector<Binding> kept;
        bool passive = false;
        for (Binding& b : bindings_) {
            if (b.command == command)
                passive = b.passive;
            else
                kept.push_back(std::move(b));
        }
        bindings_ = std::move(kept);
        auto add = [&](const nlohmann::json& chord) {
            if (chord.is_string() && !chord.get<std::string>().empty())
                bind(command, chord.get<std::string>(), passive);
        };
        if (value.is_array())
            for (const auto& chord : value)
                add(chord);
        else
            add(value);
    }
}

std::string Keymap::commandFor(const KeyChord& chord) const
{
    // Later bindings win, so a user's override beats a default on the same keys
    for (auto it = bindings_.rbegin(); it != bindings_.rend(); ++it)
        if (!it->passive && it->chord == chord)
            return it->command;
    return {};
}

std::string Keymap::shortcutText(std::string_view command) const
{
    for (const Binding& b : bindings_)
        if (b.command == command)
            return b.chord.text();
    return {};
}

namespace {

bool isLoneShift(const KeyChord& chord)
{
    return (chord.key == KI_LSHIFT || chord.key == KI_RSHIFT) && (chord.modifiers & ~KM_SHIFT) == 0;
}

constexpr auto tapTime = std::chrono::milliseconds(400);

} // namespace

bool Keymap::doubleShift(const KeyChord& chord)
{
    const auto now = std::chrono::steady_clock::now();
    if (!isLoneShift(chord)) {
        tapped_ = false;
        shiftDown_ = false;
        return false;
    }
    if (shiftDown_)
        return false; // a repeat while held
    if (tapped_ && now - tapAt_ < tapTime) {
        tapped_ = false;
        return true;
    }
    shiftDown_ = true;
    shiftDownAt_ = now;
    return false;
}

void Keymap::keyUp(const KeyChord& chord)
{
    if (chord.key != KI_LSHIFT && chord.key != KI_RSHIFT)
        return;
    const auto now = std::chrono::steady_clock::now();
    tapped_ = shiftDown_ && now - shiftDownAt_ < tapTime;
    tapAt_ = now;
    shiftDown_ = false;
}

} // namespace cm
