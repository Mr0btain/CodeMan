#pragma once

// Shortcuts: which key chord runs which command. Chords are written "Mod+Shift+N", where Mod is Ctrl on Windows and
// Linux and Cmd on macOS, so one default keymap works everywhere. The defaults follow IntelliJ; users override
// single commands in settings ("keybindings": { "command.id": "Ctrl+P" }).
//
// Passive bindings are only shown (in menus and the palette): the focused control handles those keys itself, like
// Ctrl+C in the editor or a text field.

#include <nlohmann/json.hpp>

#include <RmlUi/Core/Input.h>

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Rml {
class Event;
}

namespace cm {

struct KeyChord {
    int key = Rml::Input::KI_UNKNOWN;
    int modifiers = 0; // Rml::Input::KeyModifier bits: KM_CTRL, KM_SHIFT, KM_ALT, KM_META

    bool operator==(const KeyChord&) const = default;
    /** "Ctrl+Shift+N" (on macOS "Cmd+Shift+N") */
    std::string text() const;
    /** Parses "Mod+Shift+N", "Ctrl+F4", "Alt+1", "Shift Shift" is not a chord; nullopt if it doesn't parse */
    static std::optional<KeyChord> parse(std::string_view text);
    /** The chord of a keydown event */
    static KeyChord fromEvent(const Rml::Event& event);
};

class Keymap {
public:
    struct Binding {
        std::string command;
        KeyChord chord;
        bool passive = false;
    };

    /** CodeMan's defaults */
    static Keymap defaults();

    void bind(std::string command, std::string_view chord, bool passive = false);
    /** Replaces a command's shortcuts with the user's: { "id": "Ctrl+P" } or { "id": ["Ctrl+P", "Alt+P"] }, "" for none */
    void applyOverrides(const nlohmann::json& overrides);

    /** The command an active binding gives this chord, or empty */
    std::string commandFor(const KeyChord& chord) const;
    /** The first shortcut of [command], as text for menus; empty if it has none */
    std::string shortcutText(std::string_view command) const;

    /**
     * Feed every keydown: true when this one is the second of two quick Shift taps (Search Everywhere). A tap is a
     * press and release; holding Shift (to select text) isn't one, and any other key in between starts over
     */
    bool doubleShift(const KeyChord& chord);
    /** Feed every keyup too, for doubleShift */
    void keyUp(const KeyChord& chord);

    const std::vector<Binding>& bindings() const { return bindings_; }

private:
    std::vector<Binding> bindings_;
    std::chrono::steady_clock::time_point shiftDownAt_{};
    std::chrono::steady_clock::time_point tapAt_{};
    bool shiftDown_ = false;
    bool tapped_ = false;
};

} // namespace cm
