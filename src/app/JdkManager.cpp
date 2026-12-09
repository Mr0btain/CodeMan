// JDKs CodeMan downloads: found with the others, picked from the Disco API's list in Project JDK…, and fetched on
// their own when a project or a language server needs one and there's none (tools.download). And Gradle and Maven,
// for a build with no wrapper on a machine with neither

#include "Workbench.hpp"

#include "ext/Packs.hpp"
#include "ext/ServerInstall.hpp"

#include <tmui/App.hpp>

namespace cm {

namespace fs = std::filesystem;

std::vector<Jdk> Workbench::findAllJdks() const
{
    JdkSearch search = JdkSearch::system();
    search.roots.emplace_back(jdkDownloadFolder(), "CodeMan");
    // The full installer's, beside the other tools
    if (!bundledToolsRoot().empty())
        search.roots.emplace_back(bundledToolsRoot() / "jdks", "CodeMan");
    return findJdks(search);
}

void Workbench::setJdkSource(const std::string& base, bool allowFile)
{
    discoBase_ = base;
    discoAllowFile_ = allowFile;
}

void Workbench::needJdk(int minimum)
{
    if (downloadingJdk() || jdkDownloadFailed_)
        return;
    auto found = [&] {
        const Jdk* jdk = pickJdk(jdks_, {}, minimum);
        return jdk && jdk->compiler;
    };
    if (found())
        return;
    jdks_ = findAllJdks(); // one installed since
    if (found())
        return;
    // The LTS JDT LS runs on, or newer if that's what's needed
    const int major = std::max(minimum, defaultJdkVersion);
    const std::string label = "Temurin " + std::to_string(major);
    const std::string mode = settings_.getFromUser("tools.download", std::string("automatic"));
    if (mode == "never")
        return;
    if (mode == "ask") {
        message("No JDK " + (minimum > 0 ? std::to_string(minimum) + " or newer " : std::string()) +
                    "was found. Download " + label + " (OpenJDK)?",
                "Download", [this, major] { downloadJdk(defaultJdkDistribution, major, false); });
        return;
    }
    message("No JDK was found, so CodeMan is downloading " + label + " (OpenJDK). Project JDK… picks another.");
    downloadJdk(defaultJdkDistribution, major, false, true);
}

void Workbench::fetchJdkList(const std::string& url,
                             std::function<void(const std::optional<std::string>&, const std::string&)> done)
{
    if (jdkListCancel_)
        *jdkListCancel_ = true;
    if (jdkListThread_.joinable())
        jdkListThread_.join();
    jdkListCancel_ = std::make_shared<std::atomic<bool>>(false);
    jdkListThread_ = std::thread([this, url, done = std::move(done), cancel = jdkListCancel_, allowFile = discoAllowFile_,
                                  alive = std::weak_ptr<char>(alive_)] {
        std::string error;
        std::optional<std::string> text = fetchText(url, error, *cancel, allowFile);
        app_.post([this, alive, cancel, done, text = std::move(text), error] {
            if (alive.expired() || *cancel)
                return;
            if (jdkListThread_.joinable())
                jdkListThread_.join();
            jdkListCancel_.reset();
            done(text, error);
        });
    });
}

void Workbench::chooseJdkDistribution()
{
    status("Getting the list of JDKs…");
    fetchJdkList(disco::distributionsUrl(discoBase_), [this](const std::optional<std::string>& text, const std::string& error) {
        const std::vector<JdkDistribution> distributions = text ? disco::parseDistributions(*text) : std::vector<JdkDistribution>{};
        if (distributions.empty()) {
            message("Couldn't get the list of JDKs: " + (text ? std::string("the answer wasn't one") : error));
            return;
        }
        status("");
        quick_.open("Download a JDK", "Distribution", [this, distributions](const std::string& q) {
            std::vector<QuickItem> items;
            for (const JdkDistribution& d : distributions) {
                FuzzyMatch match = fuzzyMatch(q, d.name);
                if (!match.matched)
                    continue;
                QuickItem item;
                item.section = "Distributions";
                item.text = d.name;
                item.positions = std::move(match.positions);
                item.detail = d.id == defaultJdkDistribution ? "OpenJDK from Eclipse Adoptium: the default"
                              : d.graal                      ? "GraalVM"
                                                             : "OpenJDK";
                item.run = [this, d] {
                    status("Getting " + d.name + "'s versions…");
                    fetchJdkList(disco::packagesUrl(discoBase_, d.id, JdkPlatform::current()),
                                 [this, d](const std::optional<std::string>& list, const std::string& why) {
                                     if (!list) {
                                         message("Couldn't get " + d.name + "'s versions: " + why);
                                         return;
                                     }
                                     status("");
                                     chooseJdkVersion(d, disco::parsePackages(*list, JdkPlatform::current()));
                                 });
                };
                items.push_back(std::move(item));
            }
            return items;
        });
    });
}

void Workbench::chooseJdkVersion(const JdkDistribution& distribution, std::vector<JdkPackage> packages)
{
    if (packages.empty()) {
        message(distribution.name + " has no JDK for this platform");
        return;
    }
    // LTS releases first, newest first in each
    std::stable_sort(packages.begin(), packages.end(), [](const JdkPackage& a, const JdkPackage& b) { return a.lts && !b.lts; });
    quick_.open("Download " + distribution.name, "Version", [this, distribution, packages](const std::string& q) {
        std::vector<QuickItem> items;
        for (const JdkPackage& p : packages) {
            const std::string text = distribution.name + " " + std::to_string(p.major);
            FuzzyMatch match = fuzzyMatch(q, text + " " + p.javaVersion);
            if (!match.matched)
                continue;
            QuickItem item;
            item.section = p.lts ? "Long-term support" : "Other versions";
            item.text = text;
            std::string detail = p.javaVersion;
            if (p.size > 0)
                detail += "  ·  " + std::to_string((p.size + 500'000) / 1'000'000) + " MB";
            item.detail = detail;
            item.enabled = !downloadingJdk();
            item.run = [this, distribution, major = p.major] { downloadJdk(distribution.id, major, true); };
            items.push_back(std::move(item));
        }
        return items;
    });
}

void Workbench::downloadJdk(const std::string& distribution, int major, bool forProject, bool automatic)
{
    if (downloadingJdk()) {
        message("A JDK is being downloaded: wait for it, or cancel it in Project JDK…");
        return;
    }
    if (jdkThread_.joinable())
        jdkThread_.join();
    jdkCancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::string name = distribution == defaultJdkDistribution ? "Temurin" : distribution;
    const std::string label = name + " " + std::to_string(major);
    jdkProgress_ = "Downloading " + label;
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive](std::function<void()> work) {
        app_.post([alive, work = std::move(work)] {
            if (!alive.expired())
                work();
        });
    };
    jdkThread_ = std::thread([this, post, distribution, major, label, forProject, automatic, cancel = jdkCancel_,
                              base = discoBase_, allowFile = discoAllowFile_, root = jdkDownloadFolder()] {
        int shown = -1;
        const JdkInstallResult result = cm::downloadJdk(
            base, distribution, major, root,
            [&](const JdkInstallProgress& p) {
                const int percent = p.extracting ? 101 : p.total ? int(std::min<std::uint64_t>(100, p.bytes * 100 / p.total)) : 0;
                if (percent == shown)
                    return;
                shown = percent;
                post([this, label, percent] {
                    if (!downloadingJdk())
                        return;
                    jdkProgress_ = percent > 100 ? "Unpacking " + label : "Downloading " + label + ": " + std::to_string(percent) + "%";
                                });
            },
            *cancel, allowFile);
        post([this, result, label, forProject, automatic] { finishJdkDownload(result, label, forProject, automatic); });
    });
}

void Workbench::cancelJdkDownload()
{
    if (jdkCancel_)
        *jdkCancel_ = true;
}

void Workbench::finishJdkDownload(const JdkInstallResult& result, const std::string& label, bool forProject, bool automatic)
{
    if (jdkThread_.joinable())
        jdkThread_.join(); // this was its last word
    const bool cancelled = jdkCancel_ && *jdkCancel_;
    jdkCancel_.reset();
    jdkProgress_.clear();
    if (!result.ok) {
        if (automatic)
            jdkDownloadFailed_ = true;
        if (!cancelled)
            message("Couldn't download " + label + ": " + result.error);
            return;
    }
    jdks_ = findAllJdks();
    const Jdk* jdk = nullptr;
    for (const Jdk& j : jdks_)
        if (std::error_code ec; j.home == result.home || fs::equivalent(j.home, result.home, ec))
            jdk = &j;
    message("Downloaded " + (jdk ? jdk->name() : label) + " to " + result.home.string());
    if (forProject && hasProject())
        setProjectJdk(result.home);
    // What waited for a JDK can start now
    servers_->restartMissing();
    reloadJavaBuild();
    makeWrapperWhenReady();
}

// --- Gradle and Maven ---

std::string Workbench::buildToolOffer() const
{
    if (javaBuild_.kind == JavaBuildKind::None || !javaBuild_.wrapper.empty() || serverInstallRoot().empty())
        return {};
    const BuildToolDef* tool = packRegistry().buildTool(javaBuild_.kind == JavaBuildKind::Gradle ? "gradle" : "maven");
    if (!tool || !tool->download || !installedProgram(tool->id, tool->download).empty())
        return {};
    std::string text = tool->name + " " + tool->download->version;
    if (tool->download->size > 0)
        text += " (" + std::to_string((tool->download->size + 500'000) / 1'000'000) + " MB)";
    return text;
}

void Workbench::needBuildTool()
{
    // Only for a build CodeMan may run, with no wrapper, and nothing on the machine to run it
    if (!projectTrusted_ || downloadingBuildTool() || buildToolDownloadFailed_ || !javaBuildProgram().empty())
        return;
    const std::string offer = buildToolOffer();
    const std::string mode = settings_.getFromUser("tools.download", std::string("automatic"));
    if (offer.empty() || mode == "never")
        return;
    if (mode == "ask") {
        message("This " + javaBuild_.name() + " build has no wrapper, and " + javaBuild_.name() + " wasn't found. Download " +
                    offer + "?",
                "Download", [this] { downloadBuildTool(); });
        return;
    }
    message("This " + javaBuild_.name() + " build has no wrapper, and " + javaBuild_.name() +
            " wasn't found, so CodeMan is downloading " + offer + ".");
    downloadBuildTool(true);
}

void Workbench::downloadBuildTool(bool automatic)
{
    if (downloadingBuildTool() || javaBuild_.kind == JavaBuildKind::None)
        return;
    const BuildToolDef* tool = packRegistry().buildTool(javaBuild_.kind == JavaBuildKind::Gradle ? "gradle" : "maven");
    if (!tool || !tool->download)
        return;
    if (buildToolThread_.joinable())
        buildToolThread_.join();
    buildToolCancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::string label = tool->name + " " + tool->download->version;
    buildToolProgress_ = "Downloading " + label;
    renderJavaBuild();
    const std::weak_ptr<char> alive = alive_;
    auto post = [this, alive](std::function<void()> work) {
        app_.post([alive, work = std::move(work)] {
            if (!alive.expired())
                work();
        });
    };
    // The definition outlives the thread: the registry keeps it
    buildToolThread_ = std::thread([this, post, tool, label, automatic, cancel = buildToolCancel_] {
        int shown = -1;
        const InstallResult result = installDownload(
            tool->name, tool->id, tool->download,
            [&](const InstallProgress& p) {
                const int percent = p.extracting ? 101 : p.total ? int(std::min<std::uint64_t>(100, p.bytes * 100 / p.total)) : 0;
                if (percent == shown)
                    return;
                shown = percent;
                post([this, label, percent] {
                    if (!downloadingBuildTool())
                        return;
                    buildToolProgress_ = percent > 100 ? "Unpacking " + label : "Downloading " + label + ": " + std::to_string(percent) + "%";
                    renderJavaBuild();
                });
            },
            *cancel);
        post([this, result, label, automatic, cancelled = cancel->load()] {
            if (buildToolThread_.joinable())
                buildToolThread_.join(); // this was its last word
            buildToolCancel_.reset();
            buildToolProgress_.clear();
            if (!result.ok) {
                if (automatic)
                    buildToolDownloadFailed_ = true;
                if (!cancelled)
                    message("Couldn't download " + label + ": " + result.error);
                renderJavaBuild();
                return;
            }
            message("Downloaded " + label + " to " + fs::path(result.program).parent_path().parent_path().string());
            // Its tasks can be listed now, and JDT LS imports with it
            reloadJavaBuild();
            makeWrapperWhenReady();
            if (servers_->clientById("jdtls"))
                servers_->restart("jdtls");
        });
    });
}

} // namespace cm
