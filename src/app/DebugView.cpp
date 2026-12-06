#include "DebugView.hpp"

#include "Debugs.hpp"
#include "OutputView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

namespace cm {

namespace {

/** The attribute [name] of the row under the event's target, or empty */
std::string rowAttribute(Rml::Event& event, Rml::Element* list, const char* name)
{
    for (Rml::Element* e = event.GetTargetElement(); e && e != list; e = e->GetParentNode())
        if (const Rml::Variant* value = e->GetAttribute(name))
            return value->Get<Rml::String>();
    return {};
}

std::string describe(const Debugs& debugs)
{
    switch (debugs.state()) {
    case Debugs::State::Idle:
        return "Not debugging. Debug (Shift+F9) starts the chosen run configuration under the debugger.";
    case Debugs::State::Building:
        return "Building " + debugs.current() + "…";
    case Debugs::State::Starting:
        return "Starting " + debugs.current() + " under " + debugs.adapter() + "…";
    case Debugs::State::Running:
        return "Running.";
    case Debugs::State::Paused: {
        const std::string& reason = debugs.stopReason();
        std::string text = reason == "breakpoint" || reason == "function breakpoint" ? "Paused at a breakpoint"
                           : reason == "step"                                         ? "Paused after a step"
                           : reason == "pause"                                        ? "Paused"
                           : reason == "exception"                                    ? "Paused at an exception"
                           : reason == "signal"                                       ? "Paused by a signal"
                           : reason.empty()                                           ? "Paused"
                                                                                      : "Paused (" + reason + ")";
        for (const Debugs::Thread& t : debugs.threads())
            if (t.id == debugs.thread())
                text += ", in thread " + std::to_string(t.id) + (t.name.empty() ? "" : " (" + t.name + ")");
        return text + ".";
    }
    case Debugs::State::Exited:
        return "Ended.";
    case Debugs::State::Failed:
        return "Didn't start: the console says why.";
    }
    return {};
}

} // namespace

DebugView::DebugView(Rml::Element* content)
{
    content->SetInnerRML("<div class=\"cm-debug-main\">"
                         "<div class=\"cm-debug-frames-pane\"><div class=\"cm-debug-status tm-caption tm-muted\"/>"
                         "<div class=\"cm-debug-frames tm-scroll\" tabindex=\"0\"/></div>"
                         "<div class=\"cm-debug-variables tm-scroll\" tabindex=\"0\"/></div>"
                         "<div class=\"cm-debug-console cm-hidden\"/>");
    main_ = content->GetChild(0);
    status_ = main_->GetChild(0)->GetChild(0);
    frames_ = main_->GetChild(0)->GetChild(1);
    variables_ = main_->GetChild(1);
    consolePane_ = content->GetChild(1);
    console_ = std::make_unique<OutputView>(consolePane_, true, "A debugger command, in the chosen frame (print x): Enter runs it");
    const std::weak_ptr<char> alive = alive_;
    listen(frames_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string index = rowAttribute(event, frames_, "data-frame");
        if (!index.empty() && onFrame)
            onFrame(std::stoi(index));
    });
    listen(variables_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string path = rowAttribute(event, variables_, "data-path");
        if (!path.empty() && onToggle)
            onToggle(path);
    });
}

DebugView::~DebugView() = default;

void DebugView::focus()
{
    if (console_shown_)
        console_->focusInput();
    else
        frames_->Focus();
}

void DebugView::showConsole(bool console)
{
    console_shown_ = console;
    main_->SetClass("cm-hidden", console);
    consolePane_->SetClass("cm-hidden", !console);
}

void DebugView::show(const Debugs& debugs)
{
    const std::string status = escapeRml(describe(debugs));
    if (status_->GetInnerRML() != status)
        status_->SetInnerRML(status);
    console_->setInputEnabled(debugs.state() == Debugs::State::Paused || debugs.state() == Debugs::State::Running);

    std::string rml;
    frameRows_ = 0;
    for (std::size_t i = 0; i < debugs.frames().size(); ++i) {
        const Debugs::Frame& f = debugs.frames()[i];
        const std::string place = f.file.empty() ? "no source" : f.file.filename().string() + ":" + std::to_string(f.line);
        rml += "<div class=\"cm-debug-row" + std::string(int(i) == debugs.frame() ? " cm-selected" : "") +
               (f.file.empty() ? " cm-debug-nosource" : "") + "\" data-frame=\"" + std::to_string(i) +
               "\"><span class=\"tm-body cm-debug-name\">" + escapeRml(f.name) +
               "</span><span class=\"tm-caption tm-faint\">" + escapeRml(place) + "</span></div>";
        ++frameRows_;
    }
    if (rml != shownFrames_) {
        shownFrames_ = rml;
        frames_->SetInnerRML(rml);
    }

    rml.clear();
    variableRows_ = 0;
    for (const Debugs::Row& row : debugs.rows()) {
        const Debugs::Variable& v = row.variable;
        const std::string chevron = v.reference > 0 ? (row.expanded ? "tm://icons/chevron-down.svg" : "tm://icons/chevron-right.svg") : "";
        rml += "<div class=\"cm-debug-row cm-debug-variable" + std::string(row.scope ? " cm-debug-scope" : "") +
               "\" style=\"padding-left: " + std::to_string(4 + row.depth * 16) + "dp;\" data-path=\"" + escapeRml(row.path) + "\">";
        rml += chevron.empty() ? "<span class=\"cm-debug-chevron\"/>" : "<svg class=\"cm-debug-chevron\" src=\"" + chevron + "\"/>";
        rml += "<span class=\"tm-body cm-debug-name\">" + escapeRml(v.name) + "</span>";
        if (!row.scope) {
            rml += "<span class=\"tm-body cm-debug-value\">" + escapeRml(v.value.empty() ? std::string() : "= " + v.value) + "</span>";
            if (!v.type.empty())
                rml += "<span class=\"tm-caption tm-faint cm-debug-type\">" + escapeRml(v.type) + "</span>";
        } else if (row.loading) {
            rml += "<span class=\"tm-caption tm-faint\">Reading…</span>";
        }
        rml += "</div>";
        ++variableRows_;
    }
    if (variableRows_ == 0)
        rml = "<div class=\"tm-body tm-muted cm-debug-empty\">" +
              std::string(debugs.paused() ? "Reading the variables…" : "Variables show when the program is paused.") + "</div>";
    if (rml != shownVariables_) {
        shownVariables_ = rml;
        variables_->SetInnerRML(rml);
    }
}

} // namespace cm
