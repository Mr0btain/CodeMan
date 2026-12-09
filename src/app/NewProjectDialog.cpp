// File > New Project: a hello-world in C++ (CMake), Java (Gradle or Maven) or Kotlin (Gradle), written, opened and
// trusted (CodeMan wrote its build), with its JDK; then the build's wrapper, made by running Gradle or Maven once
// there's one to run (it may be downloading)

#include "Workbench.hpp"

#include "core/Process.hpp"
#include "core/Settings.hpp"
#include "ext/Packs.hpp"

#include <tmui/App.hpp>

#include <RmlUi/Core/ElementDocument.h>

#include <tmui/components/Button.hpp>
#include <tmui/components/Dialog.hpp>
#include <tmui/components/Inputs.hpp>
#include <tmui/components/Selection.hpp>
#include <tmui/Platform.hpp>

#include <chrono>
#include <cstdlib>

namespace cm {

namespace fs = std::filesystem;

namespace {

const char* const downloadJdkValue = "download";

NewProjectLanguage languageOf(const std::string& value)
{
    return value == "java" ? NewProjectLanguage::Java : value == "kotlin" ? NewProjectLanguage::Kotlin : NewProjectLanguage::Cpp;
}

NewProjectBuild buildOf(const std::string& value)
{
    return value == "gradle" ? NewProjectBuild::Gradle : value == "maven" ? NewProjectBuild::Maven : NewProjectBuild::CMake;
}

std::string buildValue(NewProjectBuild build)
{
    return build == NewProjectBuild::Gradle ? "gradle" : build == NewProjectBuild::Maven ? "maven" : "cmake";
}

fs::path homeFolder()
{
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    return home && *home ? fs::path(home) : fs::path();
}

/** The last line of [text] that isn't blank */
std::string lastLine(const std::string& text)
{
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    if (end == std::string::npos)
        return {};
    const std::size_t start = text.find_last_of('\n', end);
    return text.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1) + 1);
}

/** The controls of the New Project dialog */
struct NewProjectForm {
    tmui::Dialog dialog;
    tmui::Segmented language;
    tmui::Segmented build;
    tmui::TextField name;
    tmui::TextField location;
    tmui::TextField package;
    tmui::Dropdown jdk;
    Rml::Element* jvm = nullptr;
};

} // namespace

fs::path Workbench::defaultProjectLocation() const
{
    // Beside the last project, else ~/CodeManProjects
    if (!recent_.all().empty())
        if (const fs::path parent = fs::path(recent_.all().front().path).parent_path(); !parent.empty())
            return parent;
    const fs::path home = homeFolder();
    return home.empty() ? fs::path() : home / "CodeManProjects";
}

void Workbench::showNewProject()
{
    auto form = std::make_shared<NewProjectForm>();
    form->dialog = tmui::Dialog::open(app_.context(), {.title = "New Project",
                                                       .description = "A hello-world that builds, runs and has a test.",
                                                       .maxWidth = 560.f,
                                                       .dismissOnOutsideClick = false});
    newProjectDialog_ = form->dialog;
    Rml::Element* content = form->dialog.content();
    if (!content)
        return;
    content->SetClass("cm-new-project", true);
    content->SetId("new-project");
    form->language = tmui::Segmented(content, {{"cpp", "C++"}, {"java", "Java"}, {"kotlin", "Kotlin"}}, "cpp", {.label = "Language"});
    form->language.element()->SetId("new-project-language");
    form->build = tmui::Segmented(content, {{"cmake", "CMake"}}, "cmake", {.label = "Build"});
    form->build.element()->SetId("new-project-build");

    // The name, then where it goes (typed, or picked)
    std::string name = "hello";
    const fs::path location = defaultProjectLocation();
    for (int n = 2; n < 100 && fs::exists(location / name); ++n)
        name = "hello" + std::to_string(n);
    form->name = tmui::TextField(content, {.label = "Name", .value = name});
    form->name.element()->SetId("new-project-name");
    Rml::Element* row = content->AppendChild(content->GetOwnerDocument()->CreateElement("div"));
    row->SetClass("cm-new-project-row", true);
    form->location = tmui::TextField(row, {.label = "Location", .value = location.string()});
    form->location.element()->SetId("new-project-location");
    tmui::IconButton(row, "folder", "Choose a Folder").onClick([this, form, alive = std::weak_ptr<char>(alive_)] {
        tmui::platform()->pickFolder({.title = "New Project's Location", .acceptLabel = "Choose"},
                                     [form, alive](std::string path) {
                                         if (!alive.expired() && !path.empty())
                                             form->location.setValue(path);
                                     });
    });

    // Java and Kotlin: a package and a JDK (17 or newer; one found, or Temurin to download)
    form->jvm = content->AppendChild(content->GetOwnerDocument()->CreateElement("div"));
    form->jvm->SetClass("cm-new-project-jvm", true);
    form->jvm->SetId("new-project-jvm");
    form->package = tmui::TextField(form->jvm, {.label = "Package", .value = "com.example"});
    form->package.element()->SetId("new-project-package");
    jdks_ = findAllJdks();
    std::vector<tmui::Option> jdks;
    for (const Jdk& jdk : jdks_)
        if (jdk.compiler && jdk.feature >= 17)
            jdks.push_back({jdk.home.string(), jdk.name() + "  ·  " + jdk.source});
    jdks.push_back({downloadJdkValue, "Download Temurin " + std::to_string(defaultJdkVersion) + " (OpenJDK)"});
    const Jdk* picked = pickJdk(jdks_, {}, 17);
    form->jdk = tmui::Dropdown(form->jvm, jdks, picked && picked->compiler ? picked->home.string() : std::string(downloadJdkValue),
                               {.label = "JDK"});
    form->jdk.element()->SetId("new-project-jdk");
    form->jvm->SetClass("cm-hidden", true);

    // The builds and fields follow the language
    form->language.onSelect([form](const std::string& value) {
        const NewProjectLanguage language = languageOf(value);
        std::vector<tmui::Option> builds;
        for (NewProjectBuild b : buildsFor(language))
            builds.push_back({buildValue(b), buildName(b)});
        form->build.setOptions(builds);
        form->build.setValue(builds.front().value);
        form->jvm->SetClass("cm-hidden", language == NewProjectLanguage::Cpp);
    });

    auto create = [this, form]() mutable {
        NewProject project;
        project.language = languageOf(form->language.value());
        project.build = buildOf(form->build.value());
        project.name = form->name.value();
        std::string where = form->location.value();
        if (where.rfind("~", 0) == 0)
            where = homeFolder().string() + where.substr(1);
        project.location = fs::path(where).lexically_normal();
        project.package = form->package.value();
        const std::string jdkChoice = form->jdk.value();
        fs::path jdkHome;
        if (project.language != NewProjectLanguage::Cpp) {
            project.javaRelease = defaultJdkVersion;
            for (const Jdk& jdk : jdks_)
                if (jdk.home.string() == jdkChoice) {
                    jdkHome = jdk.home;
                    project.javaRelease = jdk.feature;
                }
        }
        form->name.setError("");
        form->location.setError("");
        form->package.setError("");
        if (std::string why = checkProjectName(project.name); !why.empty()) {
            form->name.setError(why);
            return;
        }
        if (project.language != NewProjectLanguage::Cpp)
            if (std::string why = checkPackage(project.package); !why.empty()) {
                form->package.setError(why);
                return;
            }
        std::string error;
        if (!createNewProject(project, jdkHome, error)) {
            form->location.setError(error);
            return;
        }
        form->dialog.close();
    };
    form->name.onSubmit([create](const std::string&) mutable { create(); });
    form->dialog.addAction("Cancel", {.variant = tmui::Variant::Secondary}, [form] { form->dialog.close(); });
    form->dialog.addAction("Create", {.variant = tmui::Variant::Primary}, create);
    form->name.focus();
}

bool Workbench::createNewProject(const NewProject& project, const fs::path& jdkHome, std::string& error)
{
    fs::path mainFile;
    if (!createProject(project, error, &mainFile))
        return false;
    if (!openProject(project.folder())) {
        error = "it was made, but couldn't be opened";
        return false;
    }
    if (project.language != NewProjectLanguage::Cpp) {
        if (!jdkHome.empty())
            setProjectJdk(jdkHome);
        else
            downloadJdk(defaultJdkDistribution, project.javaRelease, true);
    }
    // CodeMan wrote its build, so it can run it: configure, import, list the tasks
    if (!projectTrusted_)
        trustProject();
    openFile(mainFile);
    message("Made " + project.name + " in " + project.folder().string() + ".");
    if (project.build != NewProjectBuild::CMake) {
        pendingWrapper_ = project;
        makeWrapperWhenReady();
    }
    return true;
}

void Workbench::makeWrapperWhenReady()
{
    if (!pendingWrapper_ || wrapperCancel_ || !hasProject() || root_ != pendingWrapper_->folder())
        return;
    if (!javaBuild_.wrapper.empty()) {
        pendingWrapper_.reset();
        return;
    }
    // The pinned Gradle or Maven, not whatever is on the PATH (a system Gradle can be years old), and a JDK to run
    // it on: either may still be downloading
    const bool gradle = pendingWrapper_->build == NewProjectBuild::Gradle;
    const BuildToolDef* def = packRegistry().buildTool(gradle ? "gradle" : "maven");
    std::string program = def ? installedProgram(def->id, def->download) : std::string();
    if (program.empty()) {
        if (downloadingBuildTool())
            return;
        if (def && def->download && settings_.getFromUser("tools.download", std::string("automatic")) != "never" &&
            !buildToolDownloadFailed_) {
            downloadBuildTool();
            return;
        }
        program = javaBuildProgram();
    }
    const auto environment = javaBuildEnvironment();
    if (program.empty() || environment.empty())
        return;
    const std::vector<std::string> command = newProjectWrapperCommand(*pendingWrapper_, program);
    if (command.empty()) {
        pendingWrapper_.reset();
        return;
    }
    // Made in a folder of its own with nothing in it to build, so nothing of the build is read (or downloaded)
    const fs::path work = root_ / ".codeman-wrapper";
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);
    // Each stops its tool's search upward for a build to read: Gradle's for settings, Maven's for .mvn (jvm.config)
    if (gradle)
        writeFileAtomically(work / "settings.gradle.kts", "rootProject.name = \"" + pendingWrapper_->name + "\"\n");
    else
        fs::create_directories(work / ".mvn", ec);
    if (wrapperThread_.joinable())
        wrapperThread_.join();
    wrapperCancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::string tool = buildName(pendingWrapper_->build);
    status("Adding the " + tool + " wrapper…");
    wrapperThread_ = std::thread([this, command, environment, folder = root_, work, tool, cancel = wrapperCancel_,
                                  alive = std::weak_ptr<char>(alive_)] {
        ProcessOptions options;
        options.workingDir = work.string();
        options.mergeErrors = true;
        options.tree = true;
        options.session = true;
        options.environment = environment;
        std::unique_ptr<Process> process = Process::start(command, options);
        std::string output;
        int code = -1;
        if (process) {
            std::atomic<bool> finished{false};
            std::thread reader([&] {
                char buffer[4096];
                while (const std::size_t n = process->read(buffer, sizeof buffer))
                    if (output.size() < 64 * 1024)
                        output.append(buffer, n);
                finished = true;
            });
            // Five minutes at most (Maven fetches its wrapper plugin first)
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            while (!finished) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (*cancel || std::chrono::steady_clock::now() > deadline) {
                    process->stop(0);
                    break;
                }
            }
            reader.join();
            code = process->wait();
        }
        // Its files into the project: gradlew, gradlew.bat and gradle/; mvnw, mvnw.cmd and .mvn/
        bool moved = code == 0;
        if (moved)
            for (const char* name : {"gradlew", "gradlew.bat", "gradle", "mvnw", "mvnw.cmd", ".mvn"}) {
                std::error_code ec;
                // The project's own .mvn is there from the start, empty
                if (fs::is_directory(folder / name, ec) && fs::is_empty(folder / name, ec))
                    fs::remove(folder / name, ec);
                if (fs::exists(work / name, ec) && !fs::exists(folder / name, ec)) {
                    fs::rename(work / name, folder / name, ec);
                    moved = moved && !ec;
                }
            }
        {
            std::error_code ec;
            fs::remove_all(work, ec);
        }
        app_.post([this, alive, cancel, code, moved, output, tool, folder] {
            if (alive.expired())
                return;
            if (wrapperThread_.joinable())
                wrapperThread_.join(); // this was its last word
            wrapperCancel_.reset();
            pendingWrapper_.reset();
            if (*cancel)
                return;
            if (code == 0 && !moved) {
                message("Couldn't move the " + tool + " wrapper into the project. The project builds without it.");
                return;
            }
            if (code != 0) {
                const std::string said = lastLine(output);
                message("Couldn't add the " + tool + " wrapper" + (said.empty() ? std::string(".") : ": " + said) +
                        " The project builds without it.");
                return;
            }
            status("Added the " + tool + " wrapper");
            if (hasProject() && root_ == folder)
                reloadJavaBuild();
        });
    });
}

} // namespace cm
