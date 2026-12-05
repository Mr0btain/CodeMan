#include "WorkspaceEdit.hpp"

#include "core/TextBuffer.hpp"
#include "lsp/Positions.hpp"

#include <algorithm>
#include <cctype>

namespace cm {

using Json = nlohmann::json;

namespace {

LspPosition position(const Json& p)
{
    if (!p.is_object())
        return {};
    const Json line = p.value("line", Json(0)), character = p.value("character", Json(0));
    return {line.is_number_integer() ? std::max(0, line.get<int>()) : 0,
            character.is_number_integer() ? std::max(0, character.get<int>()) : 0};
}

std::optional<LspTextEdit> textEdit(const Json& e)
{
    if (!e.is_object() || !e.contains("range") || !e["range"].is_object())
        return std::nullopt;
    const Json text = e.value("newText", Json());
    if (!text.is_string())
        return std::nullopt;
    return LspTextEdit{parseRange(e["range"]), text.get<std::string>()};
}

void add(WorkspaceEditPlan& plan, const std::string& uri, const Json& edits)
{
    const std::filesystem::path path = LspClient::uriPath(uri);
    if (path.empty())
        return;
    auto it = std::find_if(plan.files.begin(), plan.files.end(), [&](const FileEdits& f) { return f.path == path; });
    if (it == plan.files.end()) {
        plan.files.push_back({path, {}});
        it = plan.files.end() - 1;
    }
    for (LspTextEdit& e : parseTextEdits(edits))
        it->edits.push_back(std::move(e));
}

} // namespace

LspRange parseRange(const Json& range)
{
    if (!range.is_object())
        return {};
    return {position(range.value("start", Json())), position(range.value("end", Json()))};
}

std::vector<LspTextEdit> parseTextEdits(const Json& edits)
{
    std::vector<LspTextEdit> out;
    if (edits.is_array())
        for (const Json& e : edits)
            if (auto edit = textEdit(e))
                out.push_back(std::move(*edit));
    return out;
}

WorkspaceEditPlan parseWorkspaceEdit(const Json& edit)
{
    WorkspaceEditPlan plan;
    if (!edit.is_object())
        return plan;
    // documentChanges wins when both are there, as the spec says
    if (edit.contains("documentChanges") && edit["documentChanges"].is_array()) {
        for (const Json& change : edit["documentChanges"]) {
            if (!change.is_object())
                continue;
            if (change.contains("kind")) {
                const Json kind = change["kind"];
                plan.unsupported.push_back((kind.is_string() ? kind.get<std::string>() : "change") + " " +
                                           std::filesystem::path(LspClient::uriPath(change.value("uri", change.value("oldUri", "")))).filename().string());
                continue;
            }
            const Json document = change.value("textDocument", Json());
            if (document.is_object() && document.contains("uri") && document["uri"].is_string())
                add(plan, document["uri"].get<std::string>(), change.value("edits", Json()));
        }
    } else if (edit.contains("changes") && edit["changes"].is_object()) {
        for (const auto& [uri, edits] : edit["changes"].items())
            add(plan, uri, edits);
    }
    return plan;
}

std::vector<TextEdit> toTextEdits(const TextBuffer& buffer, const std::vector<LspTextEdit>& edits, bool utf8)
{
    std::vector<TextEdit> out;
    out.reserve(edits.size());
    for (const LspTextEdit& e : edits) {
        const std::size_t from = fromLspPosition(buffer, e.range.start, utf8);
        const std::size_t to = std::max(from, fromLspPosition(buffer, e.range.end, utf8));
        out.push_back({from, to, e.newText});
    }
    std::stable_sort(out.begin(), out.end(), [](const TextEdit& a, const TextEdit& b) { return a.from < b.from; });
    std::vector<TextEdit> merged;
    for (TextEdit& e : out) {
        if (!merged.empty()) {
            TextEdit& last = merged.back();
            // Inserts at the same place: one edit, in order
            if (e.from == last.from && last.from == last.to) {
                last.text += e.text;
                last.to = e.to;
                continue;
            }
            if (e.from < last.to)
                continue; // overlaps: the server's mistake; keep the first
        }
        merged.push_back(std::move(e));
    }
    return merged;
}

std::string applyTextEdits(const std::string& text, const std::vector<TextEdit>& edits)
{
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    for (const TextEdit& e : edits) {
        const std::size_t from = std::min(std::max(e.from, at), text.size());
        const std::size_t to = std::min(std::max(e.to, from), text.size());
        out.append(text, at, from - at);
        out += e.text;
        at = to;
    }
    out.append(text, at, std::string::npos);
    return out;
}

std::vector<CodeAction> parseCodeActions(const Json& result)
{
    std::vector<CodeAction> fixes, rest;
    if (!result.is_array())
        return {};
    for (const Json& j : result) {
        if (!j.is_object() || !j.contains("title") || !j["title"].is_string())
            continue;
        CodeAction action;
        action.title = j["title"].get<std::string>();
        action.raw = j;
        if (j.contains("command") && j["command"].is_string()) {
            // A bare Command
            action.command = j;
        } else {
            const Json kind = j.value("kind", Json());
            action.kind = kind.is_string() ? kind.get<std::string>() : "";
            const Json preferred = j.value("isPreferred", Json());
            action.preferred = preferred.is_boolean() && preferred.get<bool>();
            if (j.contains("disabled") && j["disabled"].is_object()) {
                const Json reason = j["disabled"].value("reason", Json());
                action.disabled = reason.is_string() ? reason.get<std::string>() : "not available here";
            }
            if (j.contains("edit") && j["edit"].is_object())
                action.edit = j["edit"];
            if (j.contains("command") && j["command"].is_object())
                action.command = j["command"];
        }
        (action.kind.rfind("quickfix", 0) == 0 ? fixes : rest).push_back(std::move(action));
    }
    std::stable_partition(fixes.begin(), fixes.end(), [](const CodeAction& a) { return a.preferred; });
    fixes.insert(fixes.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
    return fixes;
}

std::optional<PrepareRename> parsePrepareRename(const Json& result)
{
    if (!result.is_object())
        return std::nullopt;
    PrepareRename out;
    if (result.contains("start")) {
        out.range = parseRange(result);
    } else if (result.contains("range")) {
        out.range = parseRange(result["range"]);
        const Json placeholder = result.value("placeholder", Json());
        if (placeholder.is_string())
            out.placeholder = placeholder.get<std::string>();
    } else if (!result.value("defaultBehavior", false)) {
        return std::nullopt;
    }
    return out;
}

bool isIdentifier(const std::string& name)
{
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])))
        return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80);
    });
}

} // namespace cm
