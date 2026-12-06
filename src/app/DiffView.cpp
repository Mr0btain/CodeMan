#include "DiffView.hpp"

#include "ext/Packs.hpp"
#include "syntax/Syntax.hpp"
#include "ui/EditorElement.hpp"
#include "ui/Listen.hpp"

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cmath>

namespace cm {

namespace fs = std::filesystem;

namespace {

Rml::Element* addDiv(Rml::Element* parent, const char* classes)
{
    Rml::Element* e = parent->AppendChild(parent->GetOwnerDocument()->CreateElement("div"));
    e->SetClassNames(classes);
    return e;
}

} // namespace

DiffView::DiffView(Rml::Element* host, Rml::Element* editors) : host_(host), editors_(editors)
{
    host_->SetClass("cm-diff", true);
    host_->SetClass("cm-hidden", true);
    Rml::Element* header = addDiv(host_, "cm-diff-header");
    title_ = header->AppendChild(host_->GetOwnerDocument()->CreateElement("span"));
    title_->SetClassNames("tm-label cm-diff-title");
    counter_ = header->AppendChild(host_->GetOwnerDocument()->CreateElement("span"));
    counter_->SetClassNames("tm-caption tm-muted");
    addDiv(header, "cm-spacer");
    header->AppendChild(host_->GetOwnerDocument()->CreateElement("div"))->SetInnerRML(
        "<svg class=\"cm-diff-button\" data-action=\"previous\" title=\"Previous Change (Shift+F7)\" src=\"tm://icons/chevron-up.svg\"/>"
        "<svg class=\"cm-diff-button\" data-action=\"next\" title=\"Next Change (F7)\" src=\"tm://icons/chevron-down.svg\"/>"
        "<svg class=\"cm-diff-button\" data-action=\"close\" title=\"Close (Escape)\" src=\"tm://icons/x.svg\"/>");
    listen(header, Rml::EventId::Click, [this](Rml::Event& event) {
        Rml::Element* target = event.GetTargetElement();
        const Rml::Variant* action = target ? target->GetAttribute("data-action") : nullptr;
        if (!action)
            return;
        const std::string what = action->Get<Rml::String>();
        if (what == "previous")
            previous();
        else if (what == "next")
            next();
        else
            close();
    });

    Rml::Element* sides = addDiv(host_, "cm-diff-sides");
    for (int i = 0; i < 2; ++i) {
        Rml::Element* side = addDiv(sides, "cm-diff-side");
        Rml::Element* caption = side->AppendChild(host_->GetOwnerDocument()->CreateElement("div"));
        caption->SetClassNames("tm-caption tm-muted cm-diff-caption");
        Rml::ElementPtr element = host_->GetOwnerDocument()->CreateElement("cm-editor");
        element->SetClassNames("tm-numeric");
        auto* editor = rmlui_dynamic_cast<EditorElement*>(side->AppendChild(std::move(element)));
        if (!editor)
            continue;
        editor->setReadOnly(true);
        editor->onShortcut([this](Rml::Event& event) { return onKey(event); });
        (i == 0 ? left_ : right_) = editor;
        (i == 0 ? leftCaption_ : rightCaption_) = caption;
    }
}

bool DiffView::onKey(Rml::Event& event)
{
    using namespace Rml::Input;
    const int key = event.GetParameter<int>("key_identifier", 0);
    const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
    const bool mods = event.GetParameter<int>("ctrl_key", 0) || event.GetParameter<int>("alt_key", 0) ||
                      event.GetParameter<int>("meta_key", 0);
    if (key == KI_F7 && !mods) {
        shift ? previous() : next();
        return true;
    }
    if (key == KI_ESCAPE && !mods && !shift) {
        close();
        return true;
    }
    return onShortcut && onShortcut(event);
}

void DiffView::show(const fs::path& path, const std::string& title, DiffSide left, DiffSide right)
{
    if (!left_ || !right_)
        return;
    path_ = path;
    changes_ = diffLines(left.text, right.text);
    // Lines of a CRLF file show without their \r: the diff compares lines, not line endings
    auto plain = [](std::string text) {
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        return text;
    };
    const LanguageDef* def = packRegistry().forFile(path);
    for (EditorElement* editor : {left_, right_}) {
        editor->setSyntax(nullptr);
        if (def && def->spec.language)
            editor->setSyntax(Syntax::create(def->spec)); // parsed with the text, at once
    }
    left_->setText(plain(std::move(left.text)));
    right_->setText(plain(std::move(right.text)));
    std::vector<EditorElement::LineShade> leftShades, rightShades;
    using Tone = EditorElement::LineShade::Tone;
    for (const LineChange& c : changes_) {
        const Tone tone = c.kind == LineChange::Kind::Modified ? Tone::Changed : c.kind == LineChange::Kind::Added ? Tone::Added : Tone::Removed;
        leftShades.push_back({c.baseLine, c.baseCount, c.baseCount ? (tone == Tone::Changed ? Tone::Changed : Tone::Removed) : Tone::Added});
        rightShades.push_back({c.line, c.count, c.count ? (tone == Tone::Changed ? Tone::Changed : Tone::Added) : Tone::Removed});
    }
    left_->setLineShades(std::move(leftShades));
    right_->setLineShades(std::move(rightShades));
    leftCaption_->SetInnerRML(escapeRml(left.caption));
    rightCaption_->SetInnerRML(escapeRml(right.caption));
    title_->SetInnerRML(escapeRml(title));
    current_ = -1;
    visible_ = true;
    editors_->SetClass("cm-hidden", true);
    host_->SetClass("cm-hidden", false);
    leftScroll_ = rightScroll_ = -1;
    left_->scrollTo(0);
    right_->scrollTo(0);
    revealFirst_ = !changes_.empty();
    renderHeader();
    right_->Focus();
}

void DiffView::close()
{
    if (!visible_)
        return;
    visible_ = false;
    host_->SetClass("cm-hidden", true);
    editors_->SetClass("cm-hidden", false);
    left_->setText({});
    right_->setText({});
    if (onClose)
        onClose();
}

void DiffView::renderHeader()
{
    std::string text;
    if (changes_.empty())
        text = "No differences";
    else if (current_ < 0)
        text = std::to_string(changes_.size()) + (changes_.size() == 1 ? " change" : " changes");
    else
        text = std::to_string(current_ + 1) + " of " + std::to_string(changes_.size()) + (changes_.size() == 1 ? " change" : " changes");
    counter_->SetInnerRML(escapeRml(text));
}

void DiffView::reveal(int index)
{
    if (changes_.empty())
        return;
    current_ = std::clamp(index, 0, int(changes_.size()) - 1);
    const LineChange& c = changes_[std::size_t(current_)];
    // Scrolled to only when it's off screen, then with a few lines of context above it
    const float lh = std::max(1.f, right_->lineHeight());
    const float y = float(c.line) * lh;
    const float height = right_->GetClientHeight();
    if (y < right_->scrollY() || y + lh * 2 > right_->scrollY() + height) {
        right_->scrollTo(std::max(0.f, float(c.line) - 3.f) * lh);
        left_->scrollTo(float(mapLine(right_->scrollY() / lh, false)) * left_->lineHeight());
    }
    leftScroll_ = left_->scrollY();
    rightScroll_ = right_->scrollY();
    right_->setCaret(right_->buffer().lineStart(std::min(c.line, right_->buffer().lineCount() - 1)));
    renderHeader();
}

void DiffView::next()
{
    revealFirst_ = false;
    if (visible_ && !changes_.empty())
        reveal(std::min(current_ + 1, int(changes_.size()) - 1));
}

void DiffView::previous()
{
    revealFirst_ = false;
    if (visible_ && !changes_.empty())
        reveal(std::max(current_ - 1, 0));
}

double DiffView::mapLine(double line, bool fromLeft) const
{
    // Before a change, the two sides are the same distance from it
    double offset = 0;
    for (const LineChange& c : changes_) {
        const double from = fromLeft ? double(c.baseLine) : double(c.line);
        const double count = fromLeft ? double(c.baseCount) : double(c.count);
        const double to = fromLeft ? double(c.line) : double(c.baseLine);
        const double toCount = fromLeft ? double(c.count) : double(c.baseCount);
        if (line < from)
            break;
        if (line < from + count) // inside it: the same fraction of the other side's lines
            return to + (count > 0 ? (line - from) / count * toCount : 0);
        offset = (to + toCount) - (from + count);
    }
    return line + offset;
}

void DiffView::update()
{
    if (!visible_ || !left_ || !right_)
        return;
    if (revealFirst_ && right_->GetClientHeight() > 0) {
        revealFirst_ = false;
        reveal(0);
    }
    const float l = left_->scrollY(), r = right_->scrollY();
    if (l != leftScroll_ && leftScroll_ >= 0 && r == rightScroll_) {
        const double line = double(l) / std::max(1.f, left_->lineHeight());
        right_->scrollTo(float(mapLine(line, true) * right_->lineHeight()));
    } else if (r != rightScroll_ && rightScroll_ >= 0 && l == leftScroll_) {
        const double line = double(r) / std::max(1.f, right_->lineHeight());
        left_->scrollTo(float(mapLine(line, false) * left_->lineHeight()));
    }
    leftScroll_ = left_->scrollY();
    rightScroll_ = right_->scrollY();
}

void DiffView::setColors(const tmui::Colors& colors)
{
    if (left_)
        left_->setColors(colors);
    if (right_)
        right_->setColors(colors);
}

} // namespace cm
