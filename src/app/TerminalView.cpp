#include "TerminalView.hpp"

#include "terminal/TerminalSession.hpp"
#include "ui/Listen.hpp"
#include "ui/TerminalElement.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <tmui/App.hpp>

#include <cctype>
#include <cstdlib>

namespace cm {

namespace fs = std::filesystem;

namespace {

bool separator(char c) { return c == '/' || c == '\\'; }

/**
 * A path that would reach another machine (or a device) when looked up: two separators of either kind first
 * (\\server, //server, /\server, \\?\, \\.\), or on Windows a root that isn't a drive letter
 */
bool networkPath(const std::string& path)
{
    if (path.size() >= 2 && separator(path[0]) && separator(path[1]))
        return true;
    if (path.find('\0') != std::string::npos)
        return true;
#ifdef _WIN32
    const fs::path p(path);
    if (p.has_root_name()) {
        const std::string root = p.root_name().string();
        if (!(root.size() == 2 && std::isalpha(static_cast<unsigned char>(root[0])) && root[1] == ':'))
            return true;
    }
#endif
    return false;
}

} // namespace

struct TerminalView::Tab {
    std::unique_ptr<TerminalSession> session;
    /** Local, Local (2), ... */
    std::string name;
};

TerminalView::TerminalView(tmui::App& app, Rml::Element* content) : app_(app)
{
    Rml::ElementDocument* document = content->GetOwnerDocument();
    content->SetClass("cm-terminal-window", true);
    strip_ = content->AppendChild(document->CreateElement("div"));
    strip_->SetClass("cm-terminal-tabs", true);
    Rml::ElementPtr element = document->CreateElement("cm-terminal");
    element->SetClassNames("tm-numeric");
    element_ = rmlui_dynamic_cast<TerminalElement*>(content->AppendChild(std::move(element)));
    if (!element_)
        return;
    element_->onShortcut = [this](Rml::Event& event) { return onShortcut && onShortcut(event); };
    element_->isLink = [this](const TextLink& link) {
        TerminalSession* s = session(current_);
        return s && !resolve(link, s->currentDirectory()).empty();
    };
    element_->onLink = [this](const TextLink& link) {
        if (link.url) {
            // Only web addresses go to the system's opener: a file:// link from a program's output could name a
            // program or a .desktop file, which the opener would run. A local file opens in the editor instead
            if (link.target.rfind("https://", 0) == 0 || link.target.rfind("http://", 0) == 0) {
                if (onOpenUrl)
                    onOpenUrl(link.target);
            } else if (const fs::path file = localFile(link.target); !file.empty() && onOpenFile) {
                onOpenFile(file, 0, 0);
            }
            return;
        }
        TerminalSession* s = session(current_);
        if (!s)
            return;
        const fs::path file = resolve(link, s->currentDirectory());
        if (!file.empty() && onOpenFile)
            onOpenFile(file, link.line, link.column);
    };

    listen(strip_, Rml::EventId::Click, [this](Rml::Event& event) {
        Rml::Element* target = event.GetTargetElement();
        for (Rml::Element* e = target; e && e != strip_; e = e->GetParentNode()) {
            if (e->IsClassSet("cm-terminal-new")) {
                newTab(folder ? folder() : fs::path());
                return;
            }
            if (const Rml::Variant* index = e->GetAttribute("data-index")) {
                const std::size_t i = std::size_t(index->Get<int>());
                const bool close = target && target->IsClassSet("cm-tab-close");
                app_.post([this, i, close, alive = std::weak_ptr<char>(alive_)] {
                    if (alive.expired())
                        return;
                    if (close)
                        closeTab(i);
                    else
                        select(i);
                });
                return;
            }
        }
    });
    listen(strip_, Rml::EventId::Mouseup, [this](Rml::Event& event) {
        // A middle click closes a tab
        if (event.GetParameter<int>("button", 0) != 2)
            return;
        for (Rml::Element* e = event.GetTargetElement(); e && e != strip_; e = e->GetParentNode())
            if (const Rml::Variant* index = e->GetAttribute("data-index")) {
                const std::size_t i = std::size_t(index->Get<int>());
                app_.post([this, i, alive = std::weak_ptr<char>(alive_)] {
                    if (!alive.expired())
                        closeTab(i);
                });
                return;
            }
    });
}

TerminalView::~TerminalView()
{
    if (element_)
        element_->setSession(nullptr);
}

fs::path TerminalView::localFile(const std::string& url)
{
    // file:///path or file://localhost/path; another host isn't this machine
    std::string_view rest = url;
    if (rest.rfind("file://", 0) != 0)
        return {};
    rest.remove_prefix(7);
    if (rest.rfind("localhost/", 0) == 0)
        rest.remove_prefix(9);
    if (rest.empty() || rest.front() != '/' || networkPath(std::string(rest)))
        return {};
    std::string path;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(rest[i + 2]))) {
            path += char(std::stoi(std::string(rest.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            path += rest[i];
        }
    }
#ifdef _WIN32
    if (path.size() > 2 && path[2] == ':')
        path.erase(0, 1); // file:///C:/x
#endif
    // Decoding mustn't make it a network path either
    if (networkPath(path))
        return {};
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
        return {};
    return fs::weakly_canonical(path, ec);
}

fs::path TerminalView::resolve(const TextLink& link, const fs::path& folder)
{
    if (link.url || link.target.empty())
        return {};
    // Network paths (\\server\share, //server/share) aren't links: looking one up on hover would reach out to the
    // server (and on Windows send it the user's credentials)
    if (networkPath(link.target))
        return {};
    fs::path path = fs::path(link.target);
    if (link.target.rfind("~/", 0) == 0) {
        const char* home = std::getenv("HOME");
#ifdef _WIN32
        if (!home)
            home = std::getenv("USERPROFILE");
#endif
        if (!home)
            return {};
        path = fs::path(home) / link.target.substr(2);
    } else if (path.is_relative()) {
        if (folder.empty())
            return {};
        path = folder / path;
    }
    // Checked again as joined: the shell's folder or $HOME could be on a share
    if (networkPath(path.string()))
        return {};
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
        return {};
    return fs::weakly_canonical(path, ec);
}

void TerminalView::newTab(const fs::path& where)
{
    if (!element_)
        return;
    auto tab = std::make_unique<Tab>();
    PtyOptions options;
    std::error_code ec;
    options.workingDir = fs::is_directory(where, ec) ? where.string() : std::string();
    if (options.workingDir.empty())
        if (const char* home = std::getenv("HOME"))
            options.workingDir = home;
    // The size it will have, as near as can be known before it's drawn; it's fitted on the first frame
    if (shell)
        options.argv = shell();
    options.environment = environment;
    options.rows = std::max(4, element_->fitRows());
    options.cols = std::max(20, element_->fitCols());
    std::weak_ptr<char> alive = alive_;
    tmui::App* app = &app_;
    tab->session = std::make_unique<TerminalSession>(options, scrollback, [app, alive, this] {
        // The reader thread: the UI thread takes it from here
        app->post([alive, this] {
            if (!alive.expired())
                poll();
        });
    });
    int number = 1;
    for (bool taken = true; taken;) {
        taken = false;
        const std::string name = number == 1 ? "Local" : "Local (" + std::to_string(number) + ")";
        for (const auto& t : tabs_)
            if (t->name == name)
                taken = true;
        if (taken)
            ++number;
    }
    tab->name = number == 1 ? "Local" : "Local (" + std::to_string(number) + ")";
    tabs_.push_back(std::move(tab));
    select(tabs_.size() - 1);
}

void TerminalView::closeTab(std::size_t index)
{
    if (index >= tabs_.size())
        return;
    const bool wasCurrent = index == current_;
    if (wasCurrent)
        element_->setSession(nullptr);
    tabs_.erase(tabs_.begin() + long(index));
    if (tabs_.empty()) {
        current_ = 0;
        render();
        if (onEmpty)
            onEmpty();
        return;
    }
    if (current_ > index || current_ >= tabs_.size())
        current_ = current_ > 0 ? current_ - 1 : 0;
    if (wasCurrent)
        element_->setSession(tabs_[current_]->session.get());
    render();
}

void TerminalView::closeAll()
{
    if (element_)
        element_->setSession(nullptr);
    tabs_.clear();
    current_ = 0;
    render();
}

void TerminalView::select(std::size_t index)
{
    if (index >= tabs_.size())
        return;
    current_ = index;
    element_->setSession(tabs_[index]->session.get());
    render();
    element_->Focus();
}

TerminalSession* TerminalView::session(std::size_t index) const
{
    return index < tabs_.size() ? tabs_[index]->session.get() : nullptr;
}

std::string TerminalView::tabName(std::size_t index) const
{
    if (index >= tabs_.size())
        return {};
    const std::string& title = tabs_[index]->session->screen().title();
    return title.empty() ? tabs_[index]->name : title;
}

void TerminalView::focus()
{
    if (tabs_.empty())
        newTab(folder ? folder() : fs::path());
    else if (element_)
        element_->Focus();
}

void TerminalView::setColors(const tmui::Colors& colors)
{
    if (element_)
        element_->setColors(colors);
}

void TerminalView::poll()
{
    // A shell that exited closes its tab, as in IntelliJ; one that never started stays, saying why
    for (std::size_t i = 0; i < tabs_.size();) {
        TerminalSession& s = *tabs_[i]->session;
        s.poll();
        if (s.exited()) {
            closeTab(i);
            continue;
        }
        ++i;
    }
    std::vector<std::string> names;
    for (std::size_t i = 0; i < tabs_.size(); ++i)
        names.push_back(tabName(i));
    if (names != shownNames_)
        render();
}

void TerminalView::render()
{
    shownNames_.clear();
    std::string rml;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        const std::string name = tabName(i);
        shownNames_.push_back(name);
        rml += "<div class=\"cm-tab" + std::string(i == current_ ? " cm-active" : "") + "\" data-index=\"" +
               std::to_string(i) + "\"><span class=\"cm-tab-name\">" + escapeRml(name) +
               "</span><svg class=\"cm-tab-close\" src=\"tm://icons/x.svg\"/></div>";
    }
    rml += "<div class=\"cm-terminal-new\" title=\"New Tab\"><svg src=\"tm://icons/plus.svg\"/></div>";
    strip_->SetInnerRML(rml);
}

} // namespace cm
