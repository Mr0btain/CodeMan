#pragma once

// The diff viewer: two versions of a file side by side, in place of the editors until it's closed (Escape, or the
// close button). Each side is a read-only editor with the file's highlighting; lines removed are shaded red on the
// left, lines added green on the right, and lines changed blue on both. Where one side has nothing, a rule marks
// the place. The sides scroll together, line for line. Next and Previous (F7, Shift+F7 in the diff) go from change to
// change.

#include "vcs/LineDiff.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tmui {
struct Colors;
} // namespace tmui
namespace Rml {
class Element;
class Event;
} // namespace Rml

namespace cm {

class EditorElement;

struct DiffSide {
    /** "HEAD", "Staged", "Working tree" */
    std::string caption;
    std::string text;
};

class DiffView {
public:
    /** [host] takes the editors' place while it shows; [editors] is hidden meanwhile */
    DiffView(Rml::Element* host, Rml::Element* editors);

    /** Shows [left] against [right]; [path] picks the highlighting and names it */
    void show(const std::filesystem::path& path, const std::string& title, DiffSide left, DiffSide right);
    void close();
    bool visible() const { return visible_; }
    const std::filesystem::path& path() const { return path_; }

    void next();
    void previous();
    const std::vector<LineChange>& changes() const { return changes_; }
    /** The change shown, -1 before the first */
    int current() const { return current_; }

    void setColors(const tmui::Colors& colors);
    /** Each frame: the other side follows the one scrolled */
    void update();

    EditorElement* left() const { return left_; }
    EditorElement* right() const { return right_; }

    std::function<void()> onClose;
    /** A key in the diff's editors that isn't the diff's own: the window's shortcuts */
    std::function<bool(Rml::Event&)> onShortcut;

private:
    void reveal(int index);
    void renderHeader();
    /** The line of the other side that [line] of [fromLeft] lines up with */
    double mapLine(double line, bool fromLeft) const;
    bool onKey(Rml::Event& event);

    Rml::Element* host_;
    Rml::Element* editors_;
    Rml::Element* title_ = nullptr;
    Rml::Element* counter_ = nullptr;
    Rml::Element* leftCaption_ = nullptr;
    Rml::Element* rightCaption_ = nullptr;
    EditorElement* left_ = nullptr;
    EditorElement* right_ = nullptr;
    std::filesystem::path path_;
    std::vector<LineChange> changes_;
    int current_ = -1;
    bool visible_ = false;
    /** The first change is revealed once the sides have their size */
    bool revealFirst_ = false;
    float leftScroll_ = 0, rightScroll_ = 0;
};

} // namespace cm
