#include "DebugView.hpp"

#include "Debugs.hpp"
#include "OutputView.hpp"

#include "ui/Listen.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <tmui/components/Button.hpp>
#include <tmui/components/Inputs.hpp>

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
        return debugs.attached() ? "Attaching " + debugs.adapter() + " to " + debugs.current() + "…"
                                 : "Starting " + debugs.current() + " under " + debugs.adapter() + "…";
    case Debugs::State::Running:
        return debugs.attached() ? "Running, attached to " + debugs.current() + ". Stop detaches." : "Running.";
    case Debugs::State::Paused: {
        const std::string& reason = debugs.stopReason();
        std::string text = reason == "breakpoint" || reason == "function breakpoint" ? "Paused at a breakpoint"
                           : reason == "step"                                         ? "Paused after a step"
                           : reason == "pause"                                        ? "Paused"
                           : reason == "exception"                                    ? "Paused at an exception"
                           : reason == "signal"                                       ? "Paused by a signal"
                           : reason == "cursor"                                       ? "Paused at the cursor"
                           : reason == "goto"                                         ? "Paused at the new execution point"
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

/** Whether [element] or one of its parents up to [list] has [className] */
bool within(Rml::Element* element, Rml::Element* list, const char* className)
{
    for (Rml::Element* e = element; e && e != list; e = e->GetParentNode())
        if (e->IsClassSet(className))
            return true;
    return false;
}

/** What a breakpoint says, for its row: "if x > 3 · from hit 3 · logs …" */
std::string details(const std::string& condition, const std::string& hitCondition, const std::string& logMessage)
{
    std::string out;
    auto add = [&](const std::string& part) { out += (out.empty() ? "" : " · ") + part; };
    if (!condition.empty())
        add("if " + condition);
    if (!hitCondition.empty())
        add("from hit " + hitCondition);
    if (!logMessage.empty())
        add("logs \u201C" + logMessage + "\u201D");
    return out;
}

/** A breakpoint's row */
std::string breakpointRow(const std::string& key, bool enabled, const std::string& mark, const std::string& name,
                          const std::string& place, const std::string& said, const std::string& problem, bool actions)
{
    std::string rml = "<div class=\"cm-debug-row cm-bp-row" + std::string(enabled ? "" : " cm-off") + "\" data-key=\"" +
                      escapeRml(key) + "\">";
    rml += "<span class=\"cm-bp-check" + std::string(enabled ? " cm-on" : "") + "\">" +
           (enabled ? "<svg src=\"tm://icons/check.svg\"/>" : "") + "</span>";
    if (!mark.empty())
        rml += "<span class=\"cm-bp-mark " + mark + "\"/>";
    rml += "<span class=\"tm-body cm-debug-name\">" + escapeRml(name) + "</span>";
    if (!place.empty())
        rml += "<span class=\"tm-caption tm-faint cm-bp-place\">" + escapeRml(place) + "</span>";
    if (!said.empty())
        rml += "<span class=\"tm-caption tm-muted cm-bp-details\">" + escapeRml(said) + "</span>";
    if (!problem.empty())
        rml += "<span class=\"tm-caption cm-bp-problem\">" + escapeRml(problem) + "</span>";
    rml += "<span class=\"cm-bp-fill\"/>";
    if (actions)
        rml += "<svg class=\"cm-bp-action cm-bp-edit\" src=\"tm://icons/edit-2.svg\"/>"
               "<svg class=\"cm-bp-action cm-bp-remove\" src=\"tm://icons/x.svg\"/>";
    return rml + "</div>";
}

} // namespace

bool DebugView::threadChoiceShown() const { return !threadsRow_->IsClassSet("cm-hidden"); }

std::vector<std::string> DebugView::paneNames() { return {"Debugger", "Console", "Breakpoints"}; }

std::string DebugView::lineKey(const std::filesystem::path& file, int line)
{
    return "L" + std::to_string(line) + ":" + file.string();
}

DebugView::DebugView(Rml::Element* content)
{
    content->SetInnerRML("<div class=\"cm-debug-main\">"
                         "<div class=\"cm-debug-frames-pane\"><div class=\"cm-debug-status tm-caption tm-muted\"/>"
                         "<div class=\"cm-debug-threads cm-hidden\"/>"
                         "<div class=\"cm-debug-frames tm-scroll\" tabindex=\"0\"/></div>"
                         "<div class=\"cm-debug-values\"><div class=\"cm-watch-row\"/>"
                         "<div class=\"cm-debug-variables tm-scroll\" tabindex=\"0\"/></div></div>"
                         "<div class=\"cm-debug-console cm-hidden\"/>"
                         "<div class=\"cm-debug-breakpoints cm-hidden\"><div class=\"cm-bp-toolbar\"/>"
                         "<div class=\"cm-bp-list tm-scroll\" tabindex=\"0\"/></div>");
    main_ = content->GetChild(0);
    status_ = main_->GetChild(0)->GetChild(0);
    threadsRow_ = main_->GetChild(0)->GetChild(1);
    frames_ = main_->GetChild(0)->GetChild(2);
    variables_ = main_->GetChild(1)->GetChild(1);
    consolePane_ = content->GetChild(1);
    breakpointsPane_ = content->GetChild(2);
    breakpointList_ = breakpointsPane_->GetChild(1);
    console_ = std::make_unique<OutputView>(consolePane_, true, "A debugger command, in the chosen frame (print x): Enter runs it");
    const std::weak_ptr<char> alive = alive_;
    listen(frames_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string index = rowAttribute(event, frames_, "data-frame");
        if (!index.empty() && onFrame)
            onFrame(std::stoi(index));
    });
    threads_ = tmui::Dropdown(threadsRow_, {}, {}, {.placeholder = "Thread", .size = tmui::Size::Small});
    threads_.onSelect([this, alive](const std::string& value) {
        if (!alive.expired() && onThread && !value.empty())
            onThread(std::stoi(value));
    });
    tmui::TextField watchField(main_->GetChild(1)->GetChild(0),
                               {.placeholder = "Add a watch: an expression, Enter adds it", .size = tmui::Size::Small,
                                .leadingIcon = "eye"});
    watchInput_ = watchField.element();
    watchField.onSubmit([this, alive, watchField](const std::string& text) mutable {
        if (alive.expired() || text.find_first_not_of(" \t") == std::string::npos)
            return;
        watchField.setValue("");
        if (onAddWatch)
            onAddWatch(text);
    });
    listen(variables_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        if (within(event.GetTargetElement(), variables_, "cm-watch-remove")) {
            const std::string index = rowAttribute(event, variables_, "data-watch");
            if (!index.empty() && onRemoveWatch)
                onRemoveWatch(std::stoi(index));
            return;
        }
        const std::string path = rowAttribute(event, variables_, "data-path");
        if (!path.empty() && onToggle)
            onToggle(path);
    });
    listenDoubleClick(variables_, [this, alive](Rml::Event& event) {
        if (alive.expired() || within(event.GetTargetElement(), variables_, "cm-debug-chevron"))
            return;
        const std::string index = rowAttribute(event, variables_, "data-watch");
        if (!index.empty()) {
            event.StopPropagation();
            if (onEditWatch)
                onEditWatch(std::stoi(index));
            return;
        }
        if (rowAttribute(event, variables_, "data-settable").empty())
            return;
        const std::string path = rowAttribute(event, variables_, "data-path");
        if (!path.empty() && onSetValue) {
            event.StopPropagation();
            onSetValue(path);
        }
    });

    Rml::Element* toolbar = breakpointsPane_->GetChild(0);
    tmui::Button(toolbar, "Add Function Breakpoint\u2026", {.variant = tmui::Variant::Secondary, .size = tmui::Size::Small})
        .onClick([this, alive] {
            if (!alive.expired() && onAddFunctionBreakpoint)
                onAddFunctionBreakpoint();
        });
    tmui::Button(toolbar, "Remove All", {.variant = tmui::Variant::Ghost, .size = tmui::Size::Small}).onClick([this, alive] {
        if (!alive.expired() && onRemoveAllBreakpoints)
            onRemoveAllBreakpoints();
    });
    listen(breakpointList_, Rml::EventId::Click, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string key = rowAttribute(event, breakpointList_, "data-key");
        if (key.empty())
            return;
        Rml::Element* target = event.GetTargetElement();
        if (within(target, breakpointList_, "cm-bp-check")) {
            if (onBreakpointEnable)
                onBreakpointEnable(key, within(target, breakpointList_, "cm-off")); // off: turn it on
        } else if (within(target, breakpointList_, "cm-bp-edit")) {
            if (onBreakpointEdit)
                onBreakpointEdit(key);
        } else if (within(target, breakpointList_, "cm-bp-remove")) {
            if (onBreakpointRemove)
                onBreakpointRemove(key);
        } else if (onBreakpointOpen) {
            onBreakpointOpen(key);
        }
    });
    listenDoubleClick(breakpointList_, [this, alive](Rml::Event& event) {
        if (alive.expired())
            return;
        const std::string key = rowAttribute(event, breakpointList_, "data-key");
        Rml::Element* target = event.GetTargetElement();
        if (!key.empty() && key[0] != 'X' && !within(target, breakpointList_, "cm-bp-check") &&
            !within(target, breakpointList_, "cm-bp-action") && onBreakpointEdit) {
            event.StopPropagation();
            onBreakpointEdit(key);
        }
    });
}

DebugView::~DebugView() = default;

void DebugView::focus()
{
    if (pane_ == Pane::Console)
        console_->focusInput();
    else if (pane_ == Pane::Breakpoints)
        breakpointList_->Focus();
    else
        frames_->Focus();
}

void DebugView::showPane(Pane pane)
{
    pane_ = pane;
    main_->SetClass("cm-hidden", pane != Pane::Debugger);
    consolePane_->SetClass("cm-hidden", pane != Pane::Console);
    breakpointsPane_->SetClass("cm-hidden", pane != Pane::Breakpoints);
}

void DebugView::showPane(const std::string& name)
{
    const std::vector<std::string> names = paneNames();
    for (std::size_t i = 0; i < names.size(); ++i)
        if (names[i] == name)
            showPane(Pane(i));
}

std::string DebugView::paneName() const { return paneNames()[std::size_t(pane_)]; }

void DebugView::show(const Debugs& debugs)
{
    const std::string status = escapeRml(describe(debugs));
    if (status_->GetInnerRML() != status)
        status_->SetInnerRML(status);
    console_->setInputEnabled(debugs.state() == Debugs::State::Paused || debugs.state() == Debugs::State::Running);

    // The threads, when there's a choice
    std::vector<tmui::Option> threadOptions;
    std::string threadKey;
    if (debugs.paused())
        for (const Debugs::Thread& t : debugs.threads()) {
            threadOptions.push_back({.value = std::to_string(t.id),
                                     .label = "Thread " + std::to_string(t.id) + (t.name.empty() ? "" : " (" + t.name + ")")});
            threadKey += threadOptions.back().value + "\x1f" + threadOptions.back().label + "\x1e";
        }
    threadKey += "@" + std::to_string(debugs.thread());
    if (threadKey != shownThreads_) {
        shownThreads_ = threadKey;
        threadChoices_ = threadOptions.size();
        threads_.setOptions(threadOptions);
        threads_.setValue(std::to_string(debugs.thread()));
        threadsRow_->SetClass("cm-hidden", threadOptions.size() < 2);
    }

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
               (v.error ? " cm-debug-error" : "") + "\" style=\"padding-left: " + std::to_string(4 + row.depth * 16) +
               "dp;\" data-path=\"" + escapeRml(row.path) + "\"" +
               (row.watch >= 0 ? " data-watch=\"" + std::to_string(row.watch) + "\"" : "") +
               (row.parent > 0 ? " data-settable=\"1\"" : "") + ">";
        rml += chevron.empty() ? "<span class=\"cm-debug-chevron\"/>" : "<svg class=\"cm-debug-chevron\" src=\"" + chevron + "\"/>";
        rml += "<span class=\"tm-body cm-debug-name\">" + escapeRml(v.name) + "</span>";
        if (!row.scope) {
            const std::string value = v.value.empty() ? std::string() : v.error ? v.value : "= " + v.value;
            rml += "<span class=\"tm-body cm-debug-value\">" + escapeRml(value) + "</span>";
            if (!v.type.empty())
                rml += "<span class=\"tm-caption tm-faint cm-debug-type\">" + escapeRml(v.type) + "</span>";
        } else if (row.loading) {
            rml += "<span class=\"tm-caption tm-faint\">Reading…</span>";
        }
        if (row.watch >= 0)
            rml += "<svg class=\"cm-bp-action cm-watch-remove\" src=\"tm://icons/x.svg\"/>";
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

    // The breakpoints: while a session runs, one the debugger couldn't place says why
    const Breakpoints& breakpoints = debugs.breakpoints();
    const bool session = debugs.state() == Debugs::State::Running || debugs.state() == Debugs::State::Paused;
    auto problem = [&](bool enabled, bool verified, const std::string& message) -> std::string {
        if (!session || !enabled || verified)
            return {};
        return message.empty() ? "not placed" : message;
    };
    rml.clear();
    breakpointRows_ = 0;
    rml += "<div class=\"tm-caption tm-muted cm-bp-section\">Lines</div>";
    for (const LineBreakpoint& b : breakpoints.all()) {
        const std::string mark = std::string(b.logpoint() ? "cm-bp-diamond" : "cm-bp-dot") + (b.conditional() ? " cm-bp-if" : "");
        rml += breakpointRow(lineKey(b.file, b.line), b.enabled, mark,
                             b.file.filename().string() + ":" + std::to_string(b.line + 1),
                             b.file.parent_path().filename().string(), details(b.condition, b.hitCondition, b.logMessage),
                             problem(b.enabled, b.verified, b.message), true);
        ++breakpointRows_;
    }
    if (breakpoints.all().empty())
        rml += "<div class=\"tm-caption tm-faint cm-bp-hint\">A click on a line number adds one; a right click, one with "
               "a condition or a log message.</div>";
    rml += "<div class=\"tm-caption tm-muted cm-bp-section\">Functions</div>";
    for (const FunctionBreakpoint& b : breakpoints.functions()) {
        rml += breakpointRow("F" + b.name, b.enabled, std::string("cm-bp-dot") + (!b.condition.empty() || !b.hitCondition.empty() ? " cm-bp-if" : ""),
                             b.name, {}, details(b.condition, b.hitCondition, {}), problem(b.enabled, b.verified, b.message), true);
        ++breakpointRows_;
    }
    if (breakpoints.functions().empty())
        rml += "<div class=\"tm-caption tm-faint cm-bp-hint\">Stops in every function of a name, wherever it is.</div>";
    rml += "<div class=\"tm-caption tm-muted cm-bp-section\">C++ exceptions</div>";
    rml += breakpointRow("Xthrown", breakpoints.exceptionsThrown(), {}, "When thrown", {}, {}, {}, false);
    rml += breakpointRow("Xcaught", breakpoints.exceptionsCaught(), {}, "When caught", {}, {}, {}, false);
    breakpointRows_ += 2;
    if (rml != shownBreakpoints_) {
        shownBreakpoints_ = rml;
        breakpointList_->SetInnerRML(rml);
    }
}

} // namespace cm
