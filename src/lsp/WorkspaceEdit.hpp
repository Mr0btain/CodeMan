#pragma once

// Edits from language servers, as data: WorkspaceEdits (rename, code actions), TextEdit lists (formatting), and
// code actions. Turning LSP positions into byte edits on a buffer, and applying them to a string, for files that
// aren't open.

#include "editor/EditModel.hpp"
#include "lsp/LspClient.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cm {

class TextBuffer;

struct FileEdits {
    std::filesystem::path path;
    std::vector<LspTextEdit> edits;
};

struct WorkspaceEditPlan {
    /** In the order the server gave them; a file named twice is merged */
    std::vector<FileEdits> files;
    /** Creating, renaming or deleting files, which CodeMan doesn't do: the edit is refused */
    std::vector<std::string> unsupported;
};

/** A WorkspaceEdit's "changes" map or "documentChanges" list */
WorkspaceEditPlan parseWorkspaceEdit(const nlohmann::json& edit);
/** A TextEdit[] (formatting's answer); entries that can't be read are left out */
std::vector<LspTextEdit> parseTextEdits(const nlohmann::json& edits);
LspRange parseRange(const nlohmann::json& range);

/**
 * LSP edits as byte edits on [buffer], sorted by offset. Inserts at the same place keep the server's order (joined
 * into one edit); an edit that overlaps the one before is dropped
 */
std::vector<TextEdit> toTextEdits(const TextBuffer& buffer, const std::vector<LspTextEdit>& edits, bool utf8);
/** Applies sorted, non-overlapping [edits] to [text] */
std::string applyTextEdits(const std::string& text, const std::vector<TextEdit>& edits);

struct CodeAction {
    std::string title;
    /** "quickfix", "refactor.extract", ... (empty for a bare Command) */
    std::string kind;
    bool preferred = false;
    /** Why it can't run now; such actions are shown but not run */
    std::string disabled;
    /** A WorkspaceEdit to apply, then a Command to run (either may be null) */
    nlohmann::json edit;
    nlohmann::json command;
    /** As the server sent it, for codeAction/resolve */
    nlohmann::json raw;
};

/** A codeAction answer: Commands and CodeActions, quick fixes first (preferred first), then the rest in order */
std::vector<CodeAction> parseCodeActions(const nlohmann::json& result);

/** What prepareRename answered: the range to rename and the name to start from; nullopt if it can't be renamed */
struct PrepareRename {
    std::optional<LspRange> range;
    std::string placeholder;
};
std::optional<PrepareRename> parsePrepareRename(const nlohmann::json& result);

/** True for a C-like identifier, what rename accepts as a new name */
bool isIdentifier(const std::string& name);

} // namespace cm
