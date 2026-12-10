#pragma once

// What language servers tell about the code at a place: hover (a popup when the mouse rests on a name, or Ctrl+Q at
// the caret) and going to a definition (Ctrl+B, or Ctrl+click). The popup is a plain element over the editor, so the
// editor keeps the keyboard.

#include "lsp/LspClient.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
class ElementDocument;
} // namespace Rml

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class EditorArea;
class LanguageServers;
class Timers;
struct EditorTab;

class CodeInsight {
public:
    CodeInsight(tmui::App& app, Timers& timers, Rml::ElementDocument* document, EditorArea& editors,
                LanguageServers& servers);
    ~CodeInsight();

    /** Hover at the caret of the active tab (Ctrl+Q) */
    void hoverAtCaret();
    /** Asks for hover at [offset] in [tab]; the popup shows beside it when the answer comes */
    void hover(EditorTab& tab, std::size_t offset);
    void hideHover();
    bool hoverVisible() const;
    /** The popup's text, as plain text (for tests) */
    std::string hoverText() const { return hoverText_; }

    /**
     * The caret moved or the text changed: soon, asks the active tab's language server for the uses of the symbol at
     * the caret (textDocument/documentHighlight), for the editor to mark. Without a server the editor marks the word
     */
    void caretMoved();

    /** Goes to the definition of what's at [offset]; false if no server can answer */
    bool gotoDefinition(EditorTab& tab, std::size_t offset);

    /**
     * Asked first on hover: while a program is paused, the debugger shows the value under the mouse. Returns false to
     * leave it to the language server; otherwise calls [show] with the popup's markdown (empty: ask the server after all)
     */
    std::function<bool(EditorTab& tab, std::size_t offset, std::function<void(const std::string& markdown)> show)> debugHover;

    /** Go to [position] in [file]; [utf8] says how its character counts */
    std::function<void(const std::filesystem::path& file, LspPosition position, bool utf8)> onNavigate;
    std::function<void(const std::string&)> onMessage;

private:
    void onMouseMove(Rml::Element* target, float x, float y);
    void showHover(EditorTab& tab, std::size_t offset, const std::string& markdown);
    /** The language server's hover, for request [serial] */
    void serverHover(EditorTab& tab, std::size_t offset, int serial);
    EditorTab* tabOf(Rml::Element* element) const;

    tmui::App& app_;
    Timers& timers_;
    Rml::ElementDocument* document_;
    EditorArea& editors_;
    LanguageServers& servers_;
    Rml::Element* popup_ = nullptr;
    std::string hoverText_;
    int timer_ = 0;
    int occurrenceTimer_ = 0;
    int occurrenceSerial_ = 0;
    void requestOccurrences();
    // Counts requests, so only the newest answer shows
    int requestSerial_ = 0;
    int definitionSerial_ = 0;
    // Where the mouse rests, and what the shown popup is for
    EditorTab* mouseTab_ = nullptr;
    float mouseX_ = 0, mouseY_ = 0;
    std::size_t shownOffset_ = std::size_t(-1);
    const EditorTab* shownTab_ = nullptr;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
