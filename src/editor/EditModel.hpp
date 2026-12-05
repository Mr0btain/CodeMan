#pragma once

// What an editor does to its text, apart from showing it: carets and selections (any number of them), editing
// commands that work on every caret at once, and undo grouped the way people type. No UI here, so all of it is
// tested without a window; EditorElement draws the model and turns keys and the mouse into these calls.
//
// Offsets are bytes into the UTF-8 text. Columns are cells: a character is one, a tab goes to the next tab stop.

#include "core/TextBuffer.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

struct Selection {
    std::size_t anchor = 0;
    std::size_t caret = 0;
    /** The column vertical moves aim for, kept across short lines; negative when not moving vertically */
    float column = -1;

    std::size_t from() const { return anchor < caret ? anchor : caret; }
    std::size_t to() const { return anchor < caret ? caret : anchor; }
    bool empty() const { return anchor == caret; }
    static Selection at(std::size_t offset) { return {offset, offset}; }
    static Selection range(std::size_t anchor, std::size_t caret) { return {anchor, caret}; }
};

/** Language details editing needs: comments and brackets. Phase 3's language packs supply these */
struct LanguageConfig {
    std::string lineComment;
    std::string blockCommentStart;
    std::string blockCommentEnd;
    /** Pairs: "()[]{}" */
    std::string brackets = "()[]{}";
    /** Quote characters that pair up when typed */
    std::string quotes = "\"'";
};

/** For a language id as EditorArea names it ("C++", "CMake", "Plain text") */
LanguageConfig languageConfigFor(std::string_view language);

/** Replaces [from, to) with [text] */
struct TextEdit {
    std::size_t from = 0;
    std::size_t to = 0;
    std::string text;
};

/** One replacement as applied, for undo: at [offset], [removed] became [inserted] */
struct TextChange {
    std::size_t offset;
    std::string removed;
    std::string inserted;
};

class EditModel {
public:
    EditModel();

    /** New text: no undo history, one caret at the start */
    void setText(std::string text);
    const TextBuffer& buffer() const { return buffer_; }

    // --- Settings ---
    int tabSize = 4;
    bool insertSpaces = true;
    /** What Enter inserts: "\n", or "\r\n" for files that use it */
    std::string newline = "\n";
    LanguageConfig language;
    /** Closing brackets and quotes are typed for you, and typed over */
    bool autoClose = true;
    bool readOnly = false;

    // --- Hooks ---
    /**
     * Smart indentation (from the language's indents query): the indentation for a line starting at [boundary], whose
     * text starts at [content] (npos: an empty line), in the text as it is; [indentOf] gives other lines'. Nothing to
     * use the simple rule: the line's indentation, one level more after an opening bracket
     */
    using IndentOf = std::function<std::string(std::size_t line)>;
    std::function<std::optional<std::string>(std::size_t boundary, std::size_t content, const IndentOf& indentOf)> smartIndent;
    /** Before each change to the buffer: replacing [offset, offset + count) with [text] (syntax wants this) */
    std::function<void(std::size_t offset, std::size_t count, std::string_view text)> beforeChange;
    /** After each change to the buffer */
    std::function<void(const TextChange& change)> afterChange;
    /** After the selections change, by editing or not */
    std::function<void()> selectionChanged;

    // --- Selections ---
    /** Sorted by position, never overlapping, never empty */
    const std::vector<Selection>& selections() const { return selections_; }
    /** The caret that scrolling and the status bar follow: the one added last */
    const Selection& primary() const { return selections_[primary_]; }
    std::size_t primaryIndex() const { return primary_; }
    /** Replaces the selections; overlapping ones merge. [primary] indexes [selections] */
    void setSelections(std::vector<Selection> selections, std::size_t primary = 0);
    /** One caret at [offset]; with [extend], the primary selection's anchor stays */
    void setCaret(std::size_t offset, bool extend = false);
    /** Adds a selection and makes it primary */
    void addSelection(Selection selection);
    bool hasSelection() const;

    // --- Undo ---
    void undo();
    void redo();
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    /** The next edit starts a new undo step instead of joining the typing before it */
    void breakUndoGroup() { groupOpen_ = false; }
    /** Names the text's state: equal ids mean equal text. Save it when saving; compare to see if it's modified */
    std::uint64_t stateId() const { return undo_.empty() ? 0 : undo_.back().id; }
    void clearUndo();

    /** How an edit joins the undo step before it */
    enum class Group { None, Typing, Deleting };

    /**
     * Applies [edits] (any order; they must not overlap) as one undo step. [after] are the selections afterwards, in
     * the new text's offsets; leave it empty to carry the current selections through the edits
     */
    void apply(std::vector<TextEdit> edits, std::vector<Selection> after = {}, Group group = Group::None);
    /** Where [offset] ends up after [edits] (sorted, applied together). [after] puts it after text inserted at it */
    static std::size_t mapOffset(std::size_t offset, const std::vector<TextEdit>& edits, bool after);

    /** Changes the text without an undo step: IME composition text, which is gone again before its commit */
    void replaceUntracked(std::size_t offset, std::size_t count, std::string_view text) { replaceRaw(offset, count, text); }

    // --- Typing ---
    /** Typing [text] at every caret: replaces selections, pairs brackets and quotes, types over closers */
    void type(std::string_view text);
    /** Inserts [text] at every caret as it is (a paste) */
    void insert(std::string_view text);
    /** Pastes: one line per caret when the counts match; [wholeLine] text (copied without a selection) goes above */
    void paste(std::string_view text, bool wholeLine);
    /** Enter: a line break, keeping indentation, one level more after an opening bracket */
    void enter();
    /** Shift+Enter and Ctrl+Alt+Enter: a new line below or above the caret's, whatever is after the caret */
    void startNewLine(bool above);
    void backspace(bool word);
    void deleteForward(bool word);
    /**
     * Ctrl+Alt+I: the lines holding a caret or selection ([wholeText]: every line) get the indentation smartIndent
     * gives them, as one undo step. False if it couldn't say for any of them
     */
    bool autoIndentLines(bool wholeText = false);
    /** Tab: indentation at each caret, or one more level for lines in a selection spanning lines */
    void tab();
    /** Shift+Tab: one level less for the selected lines */
    void unindent();

    // --- Caret moves ---
    void moveHorizontally(int direction, bool word, bool extend);
    /** Up and down by logical lines, keeping the column */
    void moveVertically(int lines, bool extend);
    /** Home (to the first non-blank, then the line start) and End */
    void moveToLineEdge(bool end, bool extend);
    void moveToDocumentEdge(bool end, bool extend);
    /** Escape: one caret, no selection */
    void collapse();

    // --- Selection commands ---
    void selectAll();
    /** The word (or run of other characters) at [offset] */
    std::pair<std::size_t, std::size_t> wordAt(std::size_t offset) const;
    void selectWordAt(std::size_t offset, bool add = false);
    /** Lines from [fromLine] to [toLine], with their line breaks */
    void selectLines(std::size_t fromLine, std::size_t toLine);
    /** A caret on the line above or below each caret, at the same column */
    void addCaretVertically(int direction);
    /** Alt+J: select the word, then add the next occurrence of the selected text. False if there is none */
    bool selectNextOccurrence();
    /** Alt+Shift+J: drops the occurrence added last */
    void unselectOccurrence();
    /** Every occurrence of the selected text, or of the word at the caret */
    void selectAllOccurrences();
    /** Ctrl+W: word, string, bracket contents, brackets, lines, everything. Ctrl+Shift+W goes back */
    void extendSelection();
    void shrinkSelection();

    // --- Line commands ---
    /** Ctrl+D: the selection, or the line, again after it */
    void duplicate();
    /** Ctrl+Y: the lines holding a caret */
    void deleteLines();
    /** Alt+Shift+Up/Down: the selected lines swap with the line above or below */
    void moveLines(int direction);
    /** Ctrl+Shift+J: the next line onto this one */
    void joinLines();
    void toggleLineComment();
    void toggleBlockComment();
    /** Ctrl+Shift+U: upper case, or lower if it's all upper already */
    void toggleCase();

    // --- Clipboard ---
    /** What copying takes: the selections, joined by line breaks; without a selection, the whole lines (wholeLine) */
    std::string copyText(bool& wholeLine) const;
    /** Removes what copyText took */
    void cut();

    // --- Queries ---
    /** The bracket matching the one at or just before [offset], if any */
    std::optional<std::pair<std::size_t, std::size_t>> bracketPair(std::size_t offset) const;
    std::size_t columnOf(std::size_t offset) const;
    std::size_t offsetAtColumn(std::size_t line, float column) const;
    /** The leading spaces and tabs of [line] */
    std::string indentationOf(std::size_t line) const;
    /** One level of indentation: a tab, or tabSize spaces */
    std::string indentUnit() const;
    /** The selections' text, joined by line breaks */
    std::string selectedText() const;

private:
    struct Transaction {
        std::vector<TextChange> changes;
        std::vector<Selection> before;
        std::vector<Selection> after;
        std::size_t primaryBefore = 0;
        std::size_t primaryAfter = 0;
        Group group = Group::None;
        std::uint64_t id = 0;
    };

    void replaceRaw(std::size_t offset, std::size_t count, std::string_view text);
    void notifySelection();
    /** Applies the same command to every selection: it gives the edit and where the caret goes */
    struct Step {
        TextEdit edit;
        // The selection afterwards, relative to edit.from in the new text (negative: before the edit)
        std::ptrdiff_t anchor;
        std::ptrdiff_t caret;
    };
    void applySteps(std::vector<Step> steps, Group group);
    /** The lines touched by each selection, merged into runs: [first, last] */
    std::vector<std::pair<std::size_t, std::size_t>> selectedLineRuns() const;
    std::size_t stepCodepoint(std::size_t offset, int direction) const;
    std::size_t stepWord(std::size_t offset, int direction) const;
    bool isCloser(char c) const;
    char closerOf(char open) const;

    TextBuffer buffer_;
    std::vector<Selection> selections_;
    std::size_t primary_ = 0;

    std::vector<Transaction> undo_;
    std::vector<Transaction> redo_;
    std::uint64_t nextId_ = 1;
    bool groupOpen_ = false;
    std::chrono::steady_clock::time_point lastEdit_{};
    bool keepExtendHistory_ = false;

    /** Selections extendSelection grew from, for shrinkSelection */
    std::vector<std::vector<Selection>> extendHistory_;
};

} // namespace cm
