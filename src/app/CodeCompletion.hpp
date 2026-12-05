#pragma once

// Completion and parameter info from language servers.
//
// - Completion pops up as you type a name, or after a trigger character such as "." or "->", or on Ctrl+Space.
//   Up and Down choose, Enter inserts, Tab replaces the rest of the name, and Escape closes it. The popup keeps
//   filtering locally as you type, and asks the server again when its list was incomplete. Beside the list, the
//   chosen item's documentation shows.
// - Items that are snippets ("area(${1:const Point &p})") have tab stops: the first is selected, and Tab goes to the
//   next.
// - Parameter info shows the signature of the call you're typing, with the current parameter in bold, after "(" or
//   "," and on Ctrl+Shift+Space.
//
// The popups are plain elements, so the editor keeps the keyboard. The keys the popups use are taken in the
// capture phase, before the editor sees them.

#include "lsp/Completion.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Rml {
class Element;
class ElementDocument;
class Event;
} // namespace Rml

namespace tmui {
class App;
} // namespace tmui

namespace cm {

class EditorArea;
class LanguageServers;
struct EditorTab;
struct TextChange;

class CodeCompletion {
public:
    CodeCompletion(tmui::App& app, Rml::ElementDocument* document, EditorArea& editors, LanguageServers& servers);
    ~CodeCompletion();

    /** Ctrl+Space: asks for completions at the caret of the active tab */
    void complete();
    /** Ctrl+Shift+Space: parameter info at the caret */
    void parameterInfo();
    void hide();
    void hideSignature();

    /** Every change to a tab's text, as it's applied */
    void textChanged(EditorTab& tab, const TextChange& change);
    /** Once a frame, after edits went to the servers: decides what to ask for, and refilters */
    void afterFrame();
    /** The active tab changed or closed: popups for another tab go away */
    void tabChanged();

    bool visible() const;
    bool signatureVisible() const;
    /** For tests: the labels shown, best first, and which is chosen */
    std::vector<std::string> shownLabels() const;
    int selectedIndex() const { return selected_; }
    std::string signatureText() const { return signatureText_; }
    /** Inserts the shown item [index]; [replaceWord] (Tab) also replaces the rest of the name after the caret */
    void accept(int index, bool replaceWord = false);
    void select(int index);

    std::function<void(const std::string&)> onMessage;

private:
    struct Request {
        bool explicitly = false;
        std::string triggerCharacter;
    };
    void request(EditorTab& tab, Request how);
    void requestSignature(EditorTab& tab, int triggerKind, const std::string& triggerCharacter);
    void show(EditorTab& tab, CompletionList list, std::size_t start, bool explicitly);
    void refilter(EditorTab& tab);
    void render();
    void renderSelection();
    void renderDocumentation();
    void place(EditorTab& tab);
    void placeSignature(EditorTab& tab);
    void showSignature(EditorTab& tab, const SignatureHelp& help);
    bool onKey(Rml::Event& event);
    /** The prefix typed since [start_], or nullopt if the caret left the name */
    std::optional<std::string> prefix(const EditorTab& tab) const;
    EditorTab* tab() const;
    bool nextStop(int direction);

    tmui::App& app_;
    Rml::ElementDocument* document_;
    EditorArea& editors_;
    LanguageServers& servers_;
    Rml::Element* popup_ = nullptr;
    Rml::Element* list_ = nullptr;
    Rml::Element* doc_ = nullptr;
    Rml::Element* signature_ = nullptr;

    // The completion shown, and for which tab and name
    std::filesystem::path path_;
    CompletionList items_;
    std::vector<CompletionMatch> matches_;
    std::size_t start_ = 0;
    std::string filtered_;
    bool explicitly_ = false;
    int selected_ = 0;
    int serial_ = 0;
    int resolveSerial_ = 0;
    // The tab is waiting for completions (a request is out)
    bool requesting_ = false;

    // Typed since the last frame: the last character, in which tab
    std::filesystem::path typedPath_;
    std::string typed_;
    bool applying_ = false;
    bool wantSignature_ = false;

    // Parameter info
    std::filesystem::path signaturePath_;
    int signatureSerial_ = 0;
    std::size_t signatureCaret_ = std::size_t(-1);
    std::string signatureText_;
    nlohmann::json activeSignature_;

    // Snippet tab stops still to visit, as byte ranges that move with edits
    struct Session {
        std::filesystem::path path;
        std::vector<std::pair<std::size_t, std::size_t>> stops;
        std::size_t next = 0;
        std::pair<std::size_t, std::size_t> span;
    };
    std::optional<Session> session_;

    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
