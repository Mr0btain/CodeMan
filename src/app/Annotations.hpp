#pragma once

// What language servers add to how code looks, for the tabs on screen:
//
// - Semantic highlighting (textDocument/semanticTokens/full): colors where the server knows more than the syntax,
//   such as parameters, fields, macros, and code an #if leaves out.
// - Inlay hints (textDocument/inlayHint): parameter names at call sites and deduced types, for the lines on screen
//   and some around them.
//
// Both are asked for once typing pauses (250 ms), and again when scrolling leaves the lines the hints cover. An
// answer for text that has changed since is dropped and asked for again. The settings editor.semanticHighlighting
// and editor.inlayHints turn them off. Files over 50,000 lines get neither.

#include "lsp/Semantic.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class EditorArea;
class LanguageServers;
class Settings;
struct EditorTab;

class Annotations {
public:
    Annotations(tmui::App& app, EditorArea& editors, LanguageServers& servers, Settings& settings);
    ~Annotations();

    /** Once a frame, after edits went to the servers */
    void afterFrame();
    /** Settings changed: drops what's shown if a feature was turned off */
    void settingsChanged();

    /** For tests: answers on their way */
    bool busy() const;

private:
    struct State {
        std::uint64_t seen = 0;        // the buffer version last looked at
        std::chrono::steady_clock::time_point changedAt{};
        std::uint64_t semanticVersion = 0; // asked for (or got) at this version; 0 for not yet
        int semanticSerial = 0;
        bool semanticOut = false;
        std::uint64_t inlayVersion = 0;
        std::size_t inlayFirst = 0, inlayLast = 0; // the lines the hints cover
        int inlaySerial = 0;
        bool inlayOut = false;
    };
    void update(EditorTab& tab, State& state, std::chrono::steady_clock::time_point now);
    void requestSemantic(EditorTab& tab, State& state);
    void requestInlays(EditorTab& tab, State& state, std::size_t first, std::size_t last);

    tmui::App& app_;
    EditorArea& editors_;
    LanguageServers& servers_;
    Settings& settings_;
    std::map<std::filesystem::path, State> states_;
    bool semanticOn_ = true;
    bool inlaysOn_ = true;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
