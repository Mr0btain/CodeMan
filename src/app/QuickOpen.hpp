#pragma once

// The popup for finding things by typing, like IntelliJ's: Go to File, Find Action, Search Everywhere (both) and
// Recent Files. Results are fuzzy matched as you type; Up and Down move, Enter opens, Escape closes.

#include <tmui/Overlay.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
}
namespace Rml {
class Element;
}

namespace cm {

struct QuickItem {
    std::string section;  // "Files", "Actions"; shown as a heading when it changes
    std::string text;     // what's matched and shown
    std::string detail;   // faint text after it (a folder, a shortcut)
    std::vector<int> positions;
    bool enabled = true;
    /** [text] is code: shown in the code font */
    bool code = false;
    std::function<void()> run;
};

class QuickOpen {
public:
    /** Gives the items for a query, best first */
    using Source = std::function<std::vector<QuickItem>(const std::string& query)>;

    explicit QuickOpen(tmui::App& app) : app_(app) {}

    /** [onCancel]: it closed without a choice (Escape, a click outside, or another popup in its place) */
    void open(std::string title, std::string placeholder, Source source, std::string query = {},
              std::function<void()> onCancel = {});
    bool isOpen() const { return overlay_.isOpen(); }
    void close() { overlay_.close(); }
    /** Asks the source again for what's typed, keeping the selection: when results arrive later (a language server) */
    void refresh();
    const std::string& query() const { return query_; }
    /** For tests: the items shown now */
    const std::vector<QuickItem>& items() const { return items_; }
    std::string title() const { return title_; }

private:
    void search(const std::string& query);
    void render();
    void move(int by);
    void choose(int index);

    tmui::App& app_;
    tmui::Overlay overlay_;
    Rml::Element* results_ = nullptr;
    Source source_;
    std::vector<QuickItem> items_;
    int selected_ = 0;
    std::string title_;
    std::string query_;
    /** Whether the popup shown now closed by a choice, and what to call if not */
    struct Closing {
        bool chose = false;
        std::function<void()> onCancel;
    };
    std::shared_ptr<Closing> closing_;
};

} // namespace cm
