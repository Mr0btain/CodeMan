#pragma once

// Find in Files, like IntelliJ's: a popup where results stream in as you type (Ctrl+Shift+F), or replace across the
// project (Ctrl+Shift+R). Enter opens the selected match; "Open in Find Window" (Ctrl+Enter) keeps the results in the
// Find tool window under the editors, grouped by file.

#include "Timers.hpp"
#include "project/FindInFiles.hpp"

#include <tmui/Overlay.hpp>
#include <tmui/components/Data.hpp>
#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tmui {
class App;
}

namespace cm {

class FindInFilesView {
public:
    /** [toolWindow] is where the Find tool window's list goes */
    FindInFilesView(tmui::App& app, Timers& timers, Rml::Element* toolWindow);
    ~FindInFilesView();

    /** Opens the popup to search [root] */
    void open(const std::filesystem::path& root, std::string query, bool replace);
    void close();
    bool isOpen() const { return overlay_.isOpen(); }

    /** Fills in what a search needs besides the query: excludes, .gitignore, editors' text */
    std::function<FindInFilesOptions()> baseOptions;
    /** Opens a file at a match */
    std::function<void(const std::filesystem::path&, std::size_t offset, std::size_t length)> onOpenMatch;
    /** Replaces matches across files; returns how many were replaced */
    std::function<std::size_t(const std::vector<FileMatches>&, const Matcher&, const std::string& replacement)> onReplaceAll;
    /** Shows or hides the Find tool window */
    std::function<void(bool)> onShowToolWindow;
    std::function<void(const std::string&)> onMessage;

    // For tests and the status bar
    void setQuery(const SearchQuery& query, const std::string& mask = {});
    bool searching() const { return searching_; }
    std::size_t matchCount() const { return matchCount_; }
    std::size_t fileCount() const { return results_.size(); }
    /** Moves the popup's results into the tool window */
    void openInToolWindow();
    /** Shows results found some other way (Find Usages) in the tool window, under [title] */
    void showResults(const std::string& title, const std::filesystem::path& root, std::vector<FileMatches> results);
    /** Puts the keyboard focus in the tool window's list */
    void focusToolWindow();
    /** Rows in the tool window (files and matches) */
    std::size_t toolRows() const { return toolRows_.size(); }
    void openToolRow(std::size_t row);

private:
    struct Row {
        std::size_t file;
        std::size_t match; // npos for the file's own row
    };

    void build(bool replace);
    void schedule();
    void search();
    void received(std::vector<FileMatches> batch);
    void finished(FindInFilesSummary summary);
    void renderPopupRow(Rml::Element* row, std::size_t index);
    void renderToolRow(Rml::Element* row, std::size_t index);
    void choose(std::size_t index);
    void move(int by);
    void showStatus();
    void fillToolWindow(const std::string& title);
    std::string relative(const std::filesystem::path& path) const;

    tmui::App& app_;
    Timers& timers_;
    FindInFiles engine_;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
    int generation_ = 0;
    int debounce_ = 0;

    // The popup
    tmui::Overlay overlay_;
    tmui::LazyColumn list_;
    Rml::Element* status_ = nullptr;
    tmui::TextField replaceField_;
    std::filesystem::path root_;
    SearchQuery query_;
    std::string mask_;
    std::string replacement_;
    std::shared_ptr<const Matcher> matcher_;
    std::string error_;
    std::vector<FileMatches> results_;
    /** (file, match) for each popup row, in order */
    std::vector<Row> flat_;
    std::size_t selected_ = 0;
    std::size_t matchCount_ = 0;
    bool searching_ = false;
    FindInFilesSummary summary_;

    // The tool window
    Rml::Element* toolHost_ = nullptr;
    tmui::LazyColumn toolList_;
    Rml::Element* toolTitle_ = nullptr;
    std::vector<FileMatches> toolResults_;
    std::filesystem::path toolRoot_;
    std::vector<Row> toolRows_;
    std::size_t toolSelected_ = 0;
};

} // namespace cm
