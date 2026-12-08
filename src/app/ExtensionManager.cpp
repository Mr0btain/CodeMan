// The extension manager (Phase 8, part 5): the Extensions window's list of packs, with what's wrong with them;
// installing from a folder, a .cmx archive or a git URL; turning packs on and off, updating and removing them.
// The files are ext/Installer's: copied in beside the others on a thread, checked, shown to the user, then moved in.
// A code extension is loaded, started and stopped while CodeMan runs; languages, servers and debug adapters are
// read when CodeMan starts, so those wait for a restart, which the list says.

#include "Workbench.hpp"

#include "ui/Listen.hpp"

#include <tmui/App.hpp>
#include <tmui/Platform.hpp>
#include <tmui/components/Button.hpp>
#include <tmui/components/Containers.hpp>
#include <tmui/components/Dialog.hpp>
#include <tmui/components/Feedback.hpp>
#include <tmui/components/Inputs.hpp>
#include <tmui/components/Menu.hpp>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include "core/Settings.hpp"

#include <fstream>

namespace fs = std::filesystem;

namespace cm {

namespace {

Rml::Element* div(Rml::Element* parent, const char* classes, const std::string& text = {})
{
    Rml::ElementPtr element = parent->GetOwnerDocument()->CreateElement("div");
    element->SetClassNames(classes);
    if (!text.empty())
        element->SetInnerRML(escapeRml(text));
    return parent->AppendChild(std::move(element));
}

/** Where a pack came from, said short: the URL, or the archive's or folder's path */
std::string originText(const InstallOrigin& origin)
{
    return origin.location;
}

bool sameOrigin(const std::optional<InstallOrigin>& a, const InstallOrigin& b)
{
    return a && a->kind == b.kind && a->location == b.location;
}

/** [folder]'s manifest declares languages, servers or adapters: what CodeMan reads only when it starts */
bool declaresStartupThings(const fs::path& folder)
{
    std::ifstream in(folder / "codeman-extension.json", std::ios::binary);
    const nlohmann::json manifest = parseJsonc(std::string(std::istreambuf_iterator<char>(in), {}));
    if (!manifest.is_object())
        return false;
    for (const char* key : {"languages", "languageServers", "debugAdapters"})
        if (manifest.contains(key) && !manifest[key].empty())
            return true;
    return false;
}

const PackInfo* userPack(const std::string& id)
{
    const PackInfo* found = nullptr;
    for (const PackInfo& p : packRegistry().packs())
        if (p.id == id && !p.folder.empty())
            found = &p;
    return found;
}

} // namespace

bool Workbench::extensionEnabled(const std::string& id) const
{
    const nlohmann::json value = settings_.userValue("extensions." + id + ".enabled");
    return !value.is_boolean() || value.get<bool>();
}

void Workbench::setExtensionsView(const std::string& view)
{
    extensionsView_ = view == "Log" ? "Log" : "Installed";
    Rml::Element* manager = document_->GetElementById("extensions-manager");
    Rml::Element* log = document_->GetElementById("extensions-log");
    if (!manager || !log)
        return;
    const bool installed = extensionsView_ == "Installed";
    if (installed)
        manager->RemoveAttribute("style");
    else
        manager->SetAttribute("style", "display: none");
    if (installed)
        log->SetAttribute("style", "display: none");
    else
        log->RemoveAttribute("style");
    if (installed)
        renderExtensionManager();
    // The header says which
    tools_->setViews("extensions", {"Installed", "Log"});
}

void Workbench::renderExtensionManager()
{
    Rml::Element* root = document_ ? document_->GetElementById("extensions-manager") : nullptr;
    if (!root)
        return;
    root->SetInnerRML("");

    Rml::Element* bar = div(root, "cm-ext-bar");
    tmui::Button install(bar, "Install", {.variant = tmui::Variant::Secondary, .size = tmui::Size::Small, .icon = "plus",
                                          .trailingIcon = "chevron-down", .disabled = installJob_ != nullptr});
    install.element()->SetId("extensions-install");
    install.onClick([this, anchor = install.element()] { showInstallChoices(anchor); });
    if (installJob_) {
        div(bar, "tm-caption tm-muted cm-ext-installing", "Installing from " + installingFrom_ + "…");
        tmui::Button(bar, "Cancel", {.variant = tmui::Variant::Ghost, .size = tmui::Size::Small}).onClick([this] {
            if (installJob_)
                installJob_->cancel();
        });
    }

    const std::vector<InstalledPack> installed = listInstalled(extensionsDir_);
    if (!restartNeeded_.empty()) {
        // By name: the manifest's, for one CodeMan hasn't loaded
        std::string text;
        for (const auto& [id, what] : restartNeeded_) {
            std::string name = extensionName(id);
            for (const InstalledPack& p : installed)
                if (p.id == id)
                    name = p.name;
            text += (text.empty() ? "" : ", ") + name + " " + what;
        }
        tmui::Notice(root, "Restart CodeMan to finish: " + text + ".", tmui::NoticeKind::Warning);
    }

    // The user's, then CodeMan's own
    div(root, "tm-caption tm-muted cm-ext-section", "Installed");
    if (installed.empty())
        div(root, "tm-body tm-muted cm-ext-empty",
            "No extensions yet. Install one from a folder, a .cmx archive or a git URL.");
    Rml::Element* list = div(root, "cm-ext-list");
    for (const InstalledPack& p : installed) {
        const PackInfo* info = nullptr;
        for (const PackInfo& pack : packRegistry().packs())
            if (pack.source == p.folder.string())
                info = &pack;
        const bool off = !p.id.empty() && !extensionEnabled(p.id);
        std::vector<std::string> problems = packRegistry().problems(p.folder.string());
        if (p.id.empty() && problems.empty())
            problems.push_back("Its codeman-extension.json can't be read");
        if (const auto trouble = extensionTrouble_.find(p.id); trouble != extensionTrouble_.end() && !off)
            problems.push_back("It stopped: " + trouble->second);

        Rml::Element* entry = div(list, "cm-ext-entry");
        entry->SetAttribute("data-extension", p.id.empty() ? p.folder.filename().string() : p.id);
        tmui::ListRow row(entry, {.title = p.name + (p.version.empty() ? "" : " " + p.version),
                                  .subtitle = p.description,
                                  .icon = "codeman://icons/extensions.svg"});
        if (off)
            tmui::Badge(row.element(), "Off", {.tone = tmui::ToneName::Neutral});
        else if (restartNeeded_.count(p.id))
            tmui::Badge(row.element(), "Restart", {.tone = tmui::ToneName::Warning});
        else if (!problems.empty())
            tmui::Badge(row.element(), problems.size() == 1 ? "Problem" : std::to_string(problems.size()) + " problems",
                        {.tone = tmui::ToneName::Danger});
        else if (info && !info->main.empty())
            tmui::Badge(row.element(), "Code", {.tone = tmui::ToneName::Accent, .dot = false});
        tmui::IconButton more(row.element(), "more-horizontal", "More", {.size = tmui::Size::Small});
        more.element()->SetClass("cm-ext-more", true);
        more.onClick([this, id = p.id, folder = p.folder, anchor = more.element()] { showExtensionMenu(anchor, id, folder); });
        Rml::Element* details = div(entry, "cm-ext-details");
        if (!p.id.empty())
            div(details, "tm-caption tm-muted",
                p.id + " · " + (p.origin ? "from " + originText(*p.origin) : "put here by hand, in " + p.folder.string()));
        if (!off)
            for (const std::string& problem : problems)
                div(details, "tm-caption cm-panel-tone-error cm-ext-problem", problem);
    }

    div(root, "tm-caption tm-muted cm-ext-section", "Built in");
    Rml::Element* builtins = div(root, "cm-ext-list");
    for (const PackInfo& pack : packRegistry().packs()) {
        if (!pack.folder.empty())
            continue;
        std::string languages;
        for (const std::string& language : pack.languages)
            if (const LanguageDef* def = packRegistry().language(language))
                languages += (languages.empty() ? "" : ", ") + def->name;
        tmui::ListRow(builtins, {.title = pack.name + (pack.version.empty() ? "" : " " + pack.version),
                                 .subtitle = !pack.description.empty() ? pack.description : languages,
                                 .icon = "codeman://icons/extensions.svg"});
    }
}

void Workbench::showInstallChoices(Rml::Element* anchor)
{
    if (installJob_) {
        message("An extension is being installed: wait for it, or cancel it in the Extensions window", "", {});
        return;
    }
    const std::vector<std::pair<std::string, std::function<void()>>> choices = {
        {"From Folder…", [this] { pickExtensionFolder(); }},
        {"From Archive (.cmx)…", [this] { pickExtensionArchive(); }},
        {"From Git URL…", [this] { askExtensionGitUrl(); }},
    };
    if (anchor) {
        std::vector<tmui::MenuItem> items;
        const char* icons[] = {"folder", "archive", "download"};
        for (std::size_t i = 0; i < choices.size(); ++i)
            items.push_back({.text = choices[i].first, .onClick = choices[i].second, .icon = icons[i]});
        tmui::openMenu(anchor, std::move(items));
        return;
    }
    auto source = [choices](const std::string& query) {
        std::vector<QuickItem> out;
        for (const auto& [text, run] : choices) {
            const FuzzyMatch match = fuzzyMatch(query, text);
            if (query.empty() || match.matched)
                out.push_back({.text = text, .positions = match.positions, .run = run});
        }
        return out;
    };
    quick_.open("Install Extension", "Where from?", std::move(source));
}

void Workbench::pickExtensionFolder()
{
    tmui::platform()->pickFolder({.title = "Install Extension from Folder", .acceptLabel = "Install"},
                                 [this, alive = std::weak_ptr<char>(alive_)](std::string path) {
                                     if (alive.expired() || path.empty())
                                         return;
                                     std::string error;
                                     if (const auto origin = originOf(path, error))
                                         installExtension(*origin);
                                     else
                                         message("Can't install from there: " + error, "", {});
                                 });
}

void Workbench::pickExtensionArchive()
{
    tmui::platform()->pickFiles({.title = "Install Extension from Archive", .acceptLabel = "Install",
                                 .filters = {{"CodeMan extension", "cmx;zip"}}},
                                [this, alive = std::weak_ptr<char>(alive_)](std::vector<std::string> paths) {
                                    if (alive.expired() || paths.empty())
                                        return;
                                    std::string error;
                                    if (const auto origin = originOf(paths.front(), error))
                                        installExtension(*origin);
                                    else
                                        message("Can't install that: " + error, "", {});
                                });
}

void Workbench::askExtensionGitUrl()
{
    auto field = std::make_shared<tmui::TextField>();
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "Install Extension from Git",
                         .description = "An https:// or ssh:// URL, or user@host:path. CodeMan clones it with git.",
                         .maxWidth = 480.f,
                         .dismissOnOutsideClick = false});
    Rml::Element* content = dialog.content();
    if (!content)
        return;
    *field = tmui::TextField(content, {.placeholder = "https://github.com/someone/codeman-thing.git"});
    field->element()->SetId("extension-git-url");
    auto ok = [this, field, dialog]() mutable {
        std::string error;
        const auto origin = originOf(field->value(), error);
        if (!origin || origin->kind != "git") {
            field->setError(origin ? "That's a path: use From Folder or From Archive" : error);
            return;
        }
        dialog.close();
        installExtension(*origin);
    };
    field->onSubmit([ok](const std::string&) mutable { ok(); });
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction("Install", {.variant = tmui::Variant::Primary}, ok);
    field->focus();
}

void Workbench::installExtension(const InstallOrigin& origin, const std::string& updating)
{
    if (installJob_) {
        message("An extension is being installed: wait for it, or cancel it in the Extensions window", "", {});
        return;
    }
    if (installThread_.joinable())
        installThread_.join();
    installJob_ = std::make_shared<InstallJob>();
    installingFrom_ = originText(origin);
    extensionLog_->addLine("Installing from " + origin.location, -1, "", false);
    setExtensionsView("Installed");
    tools_->show("extensions", false);
    // Copying, unpacking and cloning take a while: not on the UI thread
    installThread_ = std::thread([this, job = installJob_, origin, updating, dir = extensionsDir_,
                                  alive = std::weak_ptr<char>(alive_)] {
        std::string error;
        std::optional<StagedPack> staged = stage(origin, dir, error, job.get());
        app_.post([this, alive, staged = std::move(staged), error, origin, updating]() mutable {
            if (alive.expired()) {
                if (staged)
                    discard(*staged);
                return;
            }
            if (installThread_.joinable())
                installThread_.join();
            installJob_.reset();
            installingFrom_.clear();
            renderExtensionManager();
            if (!staged) {
                if (error != "cancelled") {
                    extensionLog_->addLine("Couldn't install from " + origin.location + ": " + error, -1, "error", false);
                    message("Couldn't install the extension: " + error, "Show Log", [this] {
                        setExtensionsView("Log");
                        tools_->show("extensions");
                    });
                }
                return;
            }
            confirmExtensionInstall(std::move(*staged), updating);
        });
    });
}

void Workbench::confirmExtensionInstall(StagedPack staged, const std::string& updating)
{
    if (!updating.empty() && staged.id != updating) {
        discard(staged);
        message("What's there now is " + staged.id + ", not " + updating + ": install it as an extension of its own", "",
                {});
        return;
    }
    const std::optional<fs::path> existing = installedFolder(extensionsDir_, staged.id);
    std::optional<InstallOrigin> oldOrigin;
    std::string oldVersion;
    if (existing)
        for (const InstalledPack& p : listInstalled(extensionsDir_))
            if (p.folder == *existing) {
                oldOrigin = p.origin;
                oldVersion = p.version;
            }
    const std::string verb = !updating.empty() ? "Update" : existing ? "Replace" : "Install";
    const std::string label = staged.name + (staged.version.empty() ? "" : " " + staged.version);
    auto pack = std::make_shared<StagedPack>(std::move(staged));
    auto answered = std::make_shared<bool>(false);
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = verb + " " + pack->name + "?",
                         .description = label + " (" + pack->id + "), from " + originText(pack->origin),
                         .maxWidth = 520.f,
                         .dismissOnOutsideClick = false,
                         .onDismiss = [pack, answered] {
                             if (!*answered)
                                 discard(*pack);
                             *answered = true;
                         }});
    if (Rml::Element* content = dialog.content()) {
        content->SetClass("cm-ext-confirm", true);
        if (!pack->description.empty())
            div(content, "tm-body", pack->description);
        if (existing) {
            std::string text = "It replaces the one installed" + (oldVersion.empty() ? std::string() : ", " + oldVersion) + ".";
            if (!sameOrigin(oldOrigin, pack->origin))
                text += " That one came from somewhere else, so what you allowed it to do is forgotten.";
            div(content, "tm-body", text);
        }
        if (!pack->permissions.empty()) {
            div(content, "tm-body", "When it starts, it asks to:");
            for (const std::string& permission : pack->permissions)
                div(content, "tm-body cm-permission", "• " + permissionMeaning(permission));
        }
        if (!pack->native.empty()) {
            div(content, "tm-body cm-panel-tone-warning",
                "It brings what runs outside the sandbox, and can do anything you can:");
            for (const std::string& what : pack->native)
                div(content, "tm-body cm-permission", "• " + what);
        }
        if (pack->needsRestart)
            div(content, "tm-body", "It has languages, servers or debug adapters: CodeMan takes those in when it restarts.");
        div(content, "tm-caption tm-muted", "Install extensions only from people you trust.");
    }
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [pack, answered, dialog]() mutable {
        if (!*answered)
            discard(*pack);
        *answered = true;
        dialog.close();
    });
    dialog.addAction(verb, {.variant = tmui::Variant::Primary}, [this, pack, answered, dialog]() mutable {
        if (*answered)
            return;
        *answered = true;
        dialog.close();
        finishExtensionInstall(*pack);
    });
}

void Workbench::finishExtensionInstall(const StagedPack& staged)
{
    const std::optional<fs::path> existing = installedFolder(extensionsDir_, staged.id);
    const std::optional<InstallOrigin> previous = existing ? readOrigin(*existing) : std::nullopt;
    const PackInfo* loaded = userPack(staged.id);
    const bool wasLoadedForRestart = loaded && loaded->needsRestart;
    std::string error;
    const std::optional<fs::path> folder = commit(staged, extensionsDir_, error);
    if (!folder) {
        discard(staged);
        extensionLog_->addLine("Couldn't install " + staged.id + ": " + error, -1, "error", false);
        message("Couldn't install " + staged.name + ": " + error, "", {});
        renderExtensionManager();
        return;
    }
    // A new pack with an old one's id, or one from somewhere else, doesn't get what that one was allowed
    if (!sameOrigin(previous, staged.origin))
        forgetPermissionAnswers(staged.id);
    permissionsPostponed_.erase(staged.id);
    extensionTrouble_.erase(staged.id);
    const std::string label = staged.name + (staged.version.empty() ? "" : " " + staged.version);
    extensionLog_->addLine((existing ? "Updated " : "Installed ") + staged.id + " in " + folder->string(), -1, "success",
                           false);
    if (!extensionEnabled(staged.id)) {
        message(label + " is installed, and turned off: turn it on in the Extensions window", "", {});
    } else if (!staged.needsRestart && !wasLoadedForRestart && loadCodeExtensionNow(*folder)) {
        restartNeeded_.erase(staged.id);
        message(label + (existing ? " is updated" : " is installed"), "", {});
    } else {
        restartNeeded_[staged.id] = existing ? "updated" : "installed";
        message(label + " is installed: restart CodeMan to use it", "", {});
    }
    renderExtensionManager();
}

bool Workbench::loadCodeExtensionNow(const fs::path& folder)
{
    if (declaresStartupThings(folder))
        return false;
    PackRegistry& packs = packRegistry();
    const std::size_t knownErrors = packs.errors().size();
    const bool ok = packs.addPackFolder(folder);
    for (std::size_t i = knownErrors; i < packs.errors().size(); ++i)
        extensionLog_->addLine(packs.errors()[i], -1, "error", false);
    if (!ok)
        return false;
    const PackInfo* pack = nullptr;
    for (const PackInfo& p : packs.packs())
        if (p.source == folder.string())
            pack = &p;
    if (!pack)
        return false;
    // Copied: what follows can change the registry's list
    const PackInfo info = *pack;
    addDeclaredCommands(info);
    addDeclaredToolWindows(info);
    if (!info.main.empty())
        startCodeExtension(info.id);
    return true;
}

void Workbench::updateExtension(const std::string& id)
{
    const std::optional<fs::path> folder = installedFolder(extensionsDir_, id);
    const std::optional<InstallOrigin> origin = folder ? readOrigin(*folder) : std::nullopt;
    if (!origin) {
        message(extensionName(id) + " was put in the extensions folder by hand: there's nowhere to update it from", "",
                {});
        return;
    }
    installExtension(*origin, id);
}

void Workbench::setExtensionEnabled(const std::string& id, bool enabled)
{
    if (!settings_.set("extensions." + id + ".enabled", enabled))
        message("Couldn't save that in your settings", "", {});
    const PackInfo* pack = userPack(id);
    const std::optional<fs::path> folder = installedFolder(extensionsDir_, id);
    // Done now: a code extension loaded is started or stopped (its windows say why); one that wasn't loaded is
    // loaded, or has nothing to take out
    bool now = false;
    if (pack && !pack->needsRestart) {
        if (!pack->main.empty())
            startCodeExtension(id);
        now = true;
    } else if (!pack) {
        now = !enabled || (folder && loadCodeExtensionNow(*folder));
    }
    const auto pending = restartNeeded_.find(id);
    const bool toggled = pending != restartNeeded_.end() && (pending->second == "turned on" || pending->second == "turned off");
    if (now || toggled) {
        // Done, or back to how it was when CodeMan started
        if (toggled)
            restartNeeded_.erase(pending);
    } else {
        restartNeeded_[id] = enabled ? "turned on" : "turned off";
    }
    renderExtensionManager();
}

void Workbench::removeExtension(const std::string& id, const fs::path& folder)
{
    const std::string name = id.empty() ? folder.filename().string() : extensionName(id);
    tmui::Dialog dialog = tmui::Dialog::open(
        app_.context(), {.title = "Remove " + name + "?",
                         .description = "Its folder, " + folder.string() + ", is deleted.",
                         .maxWidth = 480.f});
    dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [dialog]() mutable { dialog.close(); });
    dialog.addAction("Remove", {.variant = tmui::Variant::Danger}, [this, id, folder, name, dialog]() mutable {
        dialog.close();
        const PackInfo* pack = id.empty() ? nullptr : userPack(id);
        const bool hasWindowsOrCommands = pack && (!pack->commands.empty() || !pack->toolWindows.empty());
        if (pack && !pack->main.empty())
            extensions_->stop(id);
        std::string error;
        if (!uninstallFolder(extensionsDir_, folder, error)) {
            extensionLog_->addLine("Couldn't remove " + name + ": " + error, -1, "error", false);
            message("Couldn't remove " + name + ": " + error, "", {});
            renderExtensionManager();
            return;
        }
        extensionLog_->addLine("Removed " + (id.empty() ? folder.string() : id), -1, "", false);
        if (!id.empty()) {
            forgetPermissionAnswers(id);
            extensionTrouble_.erase(id);
            if (!pack)
                restartNeeded_.erase(id); // never loaded: nothing of it to take out
            else if (packRegistry().removeCodePack(id)) {
                if (hasWindowsOrCommands) {
                    restartNeeded_[id] = "removed";
                    extensionPanelsMessage(id, name + " was removed", "This window goes when CodeMan restarts.");
                } else {
                    restartNeeded_.erase(id);
                }
            } else {
                restartNeeded_[id] = "removed";
            }
        }
        message(name + " is removed", "", {});
        renderExtensionManager();
    });
}

void Workbench::forgetPermissionAnswers(const std::string& id)
{
    nlohmann::json all = settings_.userValue("extensions.permissions");
    if (!all.is_object() || !all.contains(id))
        return;
    all.erase(id);
    if (!settings_.set("extensions.permissions", all))
        message("Couldn't save your settings", "", {});
}

void Workbench::showExtensionMenu(Rml::Element* anchor, const std::string& id, const fs::path& folder)
{
    std::vector<tmui::MenuItem> items;
    if (!id.empty()) {
        const bool on = extensionEnabled(id);
        items.push_back({.text = on ? "Turn Off" : "Turn On",
                         .onClick = [this, id, on] { setExtensionEnabled(id, !on); },
                         .icon = on ? "eye-off" : "eye"});
        const bool hasOrigin = readOrigin(folder).has_value();
        items.push_back({.text = "Update", .onClick = [this, id] { updateExtension(id); }, .icon = "refresh-cw",
                         .enabled = hasOrigin && !installJob_});
        const PackInfo* pack = userPack(id);
        if (pack && !pack->permissions.empty())
            items.push_back({.text = "Permissions…", .onClick = [this] { showExtensionPermissions(); }, .icon = "lock"});
    }
    items.push_back({.text = "Show Log", .onClick = [this] {
                         setExtensionsView("Log");
                         tools_->show("extensions");
                     }});
    items.push_back({.text = "Remove…", .onClick = [this, id, folder] { removeExtension(id, folder); },
                     .icon = "trash-2", .destructive = true});
    tmui::openMenu(anchor, std::move(items));
}

} // namespace cm
