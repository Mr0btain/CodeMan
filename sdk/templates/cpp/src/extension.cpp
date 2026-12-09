// Word Count: the focused document's words in the status bar, and Count Words (Tools menu, Ctrl+Alt+W) for the
// selection. A starting point for an extension in C++: rename it in codeman-extension.json, then replace what's here.
//
// The functions CodeMan calls are the exports:: ones at the end. What CodeMan offers is in the codeman::extension
// namespaces, made from wit/extension.wit (see the SDK's guide for each call).

#include "extension_cpp.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

namespace host = codeman::extension::host;
namespace types = codeman::extension::types;
namespace window = codeman::extension::window;
namespace workspace = codeman::extension::workspace;

namespace {

constexpr std::string_view statusId = "wordcount.status";
constexpr std::string_view countCommand = "wordcount.count";

std::size_t countWords(std::string_view text)
{
    std::size_t words = 0;
    bool inWord = false;
    for (unsigned char c : text) {
        const bool space = std::isspace(c) != 0;
        if (!space && !inWord)
            ++words;
        inWord = !space;
    }
    return words;
}

/** The byte offset of a line and column (a byte count) in [text] */
std::size_t offsetOf(std::string_view text, const types::Position& at)
{
    std::size_t offset = 0;
    for (std::uint32_t line = 0; line < at.line; ++line) {
        const std::size_t end = text.find('\n', offset);
        if (end == std::string_view::npos)
            return text.size();
        offset = end + 1;
    }
    return std::min(text.size(), offset + at.column);
}

std::string plural(std::size_t n, std::string_view what)
{
    return std::to_string(n) + " " + std::string(what) + (n == 1 ? "" : "s");
}

/** Shows the focused document's count in the status bar, or nothing if no editor has focus */
void updateStatus()
{
    const auto selection = workspace::CurrentSelection();
    if (!selection) {
        window::SetStatus(statusId, "", "", std::nullopt);
        return;
    }
    const auto text = workspace::ReadFile(selection->path.get_view());
    if (!text)
        return;
    window::SetStatus(statusId, plural(countWords(text->get_view()), "word"), "Words in this document; click to count the selection",
                      countCommand);
}

} // namespace

std::expected<void, wit::string> exports::extension::Activate()
{
    // Called once, when CodeMan starts the extension. The commands in the manifest are already there
    workspace::Subscribe(types::EventKinds::kOpened | types::EventKinds::kChanged | types::EventKinds::kClosed);
    updateStatus();
    return {};
}

std::expected<void, wit::string> exports::extension::RunCommand(wit::string id)
{
    if (id.get_view() != countCommand)
        return std::unexpected(wit::string::from_view("no command " + id.to_string()));
    const auto selection = workspace::CurrentSelection();
    if (!selection)
        return std::unexpected(wit::string::from_view("Open a file to count its words"));
    const auto text = workspace::ReadFile(selection->path.get_view());
    if (!text)
        return std::unexpected(wit::string::from_view(text.error().get_view()));

    std::size_t from = offsetOf(text->get_view(), selection->anchor);
    std::size_t to = offsetOf(text->get_view(), selection->caret);
    if (from > to)
        std::swap(from, to);
    const bool whole = from == to; // nothing selected: the whole document
    const std::string_view counted = whole ? text->get_view() : text->get_view().substr(from, to - from);
    host::ShowMessage(types::Level::kInfo,
                      plural(countWords(counted), "word") + (whole ? " in this document" : " selected"));
    return {};
}

void exports::extension::OnEvent(types::Event event)
{
    // Called on the extension's own thread, for what it subscribed to in Activate
    std::visit([](const auto&) { updateStatus(); }, event.variants);
}

void exports::extension::OnPanelEvent(wit::string, wit::string, wit::string)
{
    // For tool windows ("toolWindows" in the manifest). This extension has none
}
