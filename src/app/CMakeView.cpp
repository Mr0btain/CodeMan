#include "CMakeView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <tmui/tmui.hpp>

namespace cm {

CMakeView::CMakeView(Rml::Element* content)
{
    content->SetInnerRML("<div class=\"cm-cmake-banner cm-hidden\"><span class=\"tm-body\">CMake runs this project's "
                         "CMakeLists.txt, which can run any command. Configure it only if you trust where it came "
                         "from.</span></div><div class=\"cm-cmake-log tm-scroll\" tabindex=\"0\"/>");
    banner_ = content->GetChild(0);
    bannerText_ = banner_->GetChild(0);
    log_ = content->GetChild(1);
    const std::weak_ptr<char> alive = alive_;
    trustButton_ = tmui::Button(banner_, "Trust and Configure", {.variant = tmui::Variant::Primary, .size = tmui::Size::Small})
                       .onClick([this, alive] {
                           if (!alive.expired() && onTrust)
                               onTrust();
                       })
                       .element();
}

void CMakeView::showTrust(bool show, bool makefile)
{
    banner_->SetClass("cm-hidden", !show);
    if (!show)
        return;
    const char* text = makefile ? "make reads this project's Makefile, which can run any command even before building. "
                                  "Load it only if you trust where it came from."
                                : "CMake runs this project's CMakeLists.txt, which can run any command. Configure it only "
                                  "if you trust where it came from.";
    if (bannerText_->GetInnerRML() != text)
        bannerText_->SetInnerRML(text);
    tmui::Button(trustButton_).setText(makefile ? "Trust and Load" : "Trust and Configure");
}

void CMakeView::focus() { log_->Focus(); }

void CMakeView::output(const std::string& text, bool start)
{
    if (start) {
        while (log_->GetNumChildren() > 0)
            log_->RemoveChild(log_->GetChild(0));
        partial_.clear();
        lines_ = 0;
        tone_.clear();
    }
    partial_ += text;
    std::size_t newline;
    while ((newline = partial_.find('\n')) != std::string::npos) {
        std::string line = partial_.substr(0, newline);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        partial_.erase(0, newline + 1);
        addLine(line);
    }
    // Follow the end
    log_->SetScrollTop(log_->GetScrollHeight());
}

void CMakeView::addLine(const std::string& line)
{
    // "CMake Error at CMakeLists.txt:3 (add_executable):" starts a block; its indented lines belong to it
    if (line.rfind("CMake Error", 0) == 0)
        tone_ = "cm-cmake-error";
    else if (line.rfind("CMake Warning", 0) == 0 || line.rfind("CMake Deprecation Warning", 0) == 0)
        tone_ = "cm-cmake-warning";
    else if (!line.empty() && line[0] != ' ')
        tone_.clear();
    Rml::ElementPtr div = log_->GetOwnerDocument()->CreateElement("div");
    div->SetClassNames("cm-cmake-line tm-body" + (tone_.empty() ? std::string() : " " + tone_));
    div->SetInnerRML(line.empty() ? "&nbsp;" : escapeRml(line));
    log_->AppendChild(std::move(div));
    ++lines_;
}

} // namespace cm
