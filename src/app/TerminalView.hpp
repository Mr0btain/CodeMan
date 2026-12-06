#pragma once

// The Terminal tool window: tabs, each the user's shell on a pseudo-terminal (TerminalSession), started in the
// project's folder. One <cm-terminal> shows the chosen tab. A tab closes when its shell exits; the window hides
// when the last one does. The tab's name is the title its shell sets ("me@host: ~/src"), or "Local".

#include "terminal/Links.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
struct Colors;
} // namespace tmui
namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class TerminalElement;
class TerminalSession;

class TerminalView {
public:
    TerminalView(tmui::App& app, Rml::Element* content);
    ~TerminalView();

    /** A new tab with the user's shell in [folder], chosen */
    void newTab(const std::filesystem::path& folder);
    void closeTab(std::size_t index);
    void select(std::size_t index);
    std::size_t count() const { return tabs_.size(); }
    std::size_t current() const { return current_; }
    TerminalSession* session(std::size_t index) const;
    TerminalElement* element() const { return element_; }
    std::string tabName(std::size_t index) const;
    /** Closes every tab (the project closes) */
    void closeAll();

    void focus();
    void setColors(const tmui::Colors& colors);
    /** Brings every tab's output in (the chosen one's is also taken each frame) */
    void poll();

    /** The program for new tabs and its arguments; empty for the user's shell */
    std::function<std::vector<std::string>()> shell;
    /** Variables new tabs get on top of CodeMan's */
    std::vector<std::pair<std::string, std::string>> environment;
    std::size_t scrollback = 10000;
    /** Where tabs start when nothing else says: the project's folder */
    std::function<std::filesystem::path()> folder;
    /** A key the IDE takes from the terminal (see TerminalElement::onShortcut) */
    std::function<bool(Rml::Event&)> onShortcut;
    /** A file reference was clicked, resolved to an absolute path */
    std::function<void(const std::filesystem::path& file, int line, int column)> onOpenFile;
    std::function<void(const std::string& url)> onOpenUrl;
    /** The last tab closed */
    std::function<void()> onEmpty;

    /** [link]'s file, relative to [session]'s folder now, if it exists */
    static std::filesystem::path resolve(const TextLink& link, const std::filesystem::path& folder);
    /** The local file a file:// address names, if it's on this machine and exists; empty otherwise */
    static std::filesystem::path localFile(const std::string& url);

private:
    struct Tab;
    void render();

    tmui::App& app_;
    Rml::Element* strip_ = nullptr;
    TerminalElement* element_ = nullptr;
    std::vector<std::unique_ptr<Tab>> tabs_;
    std::size_t current_ = 0;
    std::vector<std::string> shownNames_;
    std::shared_ptr<char> alive_ = std::make_shared<char>();
};

} // namespace cm
