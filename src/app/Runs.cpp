#include "Runs.hpp"

#include "Builds.hpp"
#include "CMakeProjects.hpp"
#include "ProcessRunner.hpp"
#include "dap/DapClient.hpp"

#include <tmui/App.hpp>

#include <algorithm>
#include <cstdio>

namespace cm {

namespace fs = std::filesystem;

Runs::Runs(tmui::App& app, CMakeProjects& cmake, Builds& builds)
    : app_(app), cmake_(cmake), builds_(builds), runner_(std::make_unique<ProcessRunner>(app))
{
    runner_->onOutput = [this](const std::string& chunk) {
        partial_ += chunk;
        std::size_t newline;
        while ((newline = partial_.find('\n')) != std::string::npos) {
            std::string text = partial_.substr(0, newline);
            partial_.erase(0, newline + 1);
            if (!text.empty() && text.back() == '\r')
                text.pop_back();
            line(text);
        }
    };
    runner_->onExit = [this](int code) { finish(code); };
}

Runs::~Runs() { endSession(); }

void Runs::changed()
{
    if (onChange)
        onChange();
}

const RunConfiguration* Runs::find(const std::string& name) const
{
    for (const RunConfiguration& c : configs_)
        if (c.name == name)
            return &c;
    return nullptr;
}

const RunConfiguration* Runs::selected() const { return selected_.empty() ? nullptr : find(selected_); }

void Runs::setConfigurations(std::vector<RunConfiguration> configs)
{
    configs_ = std::move(configs);
    if (cmake_.model().ok)
        syncRunConfigurations(configs_, cmake_.model());
    changed();
}

void Runs::select(const std::string& name)
{
    selected_ = name;
    // Build builds what Run would run
    if (const RunConfiguration* config = selected())
        builds_.setTarget(config->target);
    changed();
}

void Runs::modelChanged()
{
    if (!cmake_.model().ok)
        return;
    std::vector<RunConfiguration> before = configs_;
    syncRunConfigurations(configs_, cmake_.model());
    if (configs_ == before)
        return;
    // A project's first executables: choose the first, as CLion does, unless a build target was chosen
    if (before.empty() && !configs_.empty() && selected_.empty() && builds_.target().empty())
        select(configs_.front().name);
    changed();
}

bool Runs::run() { return run(selected_); }

bool Runs::run(const std::string& name)
{
    const RunConfiguration* config = find(name);
    if (!config) {
        if (onMessage)
            onMessage(configs_.empty() ? "There's nothing to run: the project has no executable targets yet"
                                       : "Choose a run configuration first");
        return false;
    }
    if (!config->java() && cmake_.state() == CMakeProjects::State::Untrusted) {
        if (onMessage)
            onMessage("Running runs this project's code. " + cmake_.trustHint());
        return false;
    }
    runner_->stop();
    endSession();
    current_ = config->name;
    output_.clear();
    partial_.clear();
    problems_.clear();
    exitCode_ = 0;
    parser_.reset();
    if (onStart)
        onStart();
    if (config->java()) {
        launchJava(*config);
        return true;
    }
    if (config->buildFirst) {
        if (!builds_.build(config->target, BuildAction::Build)) {
            state_ = State::Failed;
            changed();
            return false;
        }
        line("Building " + config->target + " first…", false);
        state_ = State::Building;
        changed();
        return true;
    }
    launch();
    return true;
}

void Runs::buildFinished(bool ok)
{
    if (state_ != State::Building || preparingJava_ || dap_)
        return;
    if (!ok) {
        line("The build failed, so " + current_ + " didn't run. Its errors are in the Build window.", false);
        ++runs_;
        state_ = State::Failed;
        changed();
        return;
    }
    launch();
}

void Runs::launch()
{
    const RunConfiguration* config = find(current_);
    auto fail = [&](const std::string& why) {
        line(why, false);
        ++runs_;
        state_ = State::Failed;
        changed();
    };
    if (!config)
        return fail("There's no configuration " + current_ + " any more.");
    std::string why;
    const fs::path executable = this->executable(*config, why);
    if (executable.empty())
        return fail(why);
    const fs::path dir = runWorkingDir(*config, cmake_.root(), executable);
    std::vector<std::string> command = {executable.string()};
    for (std::string& arg : splitArguments(config->arguments))
        command.push_back(std::move(arg));
    startCommand(command, dir, environment(*config));
}

void Runs::startCommand(const std::vector<std::string>& command, const fs::path& dir,
                        const std::vector<std::pair<std::string, std::string>>& environment)
{
    parser_ = std::make_unique<BuildOutputParser>(dir);
    line(showCommand(command), false);
    started_ = std::chrono::steady_clock::now();
    if (!runner_->start(command, dir, environment)) {
        line("It didn't start. Is " + dir.string() + " a folder?", false);
        ++runs_;
        state_ = State::Failed;
        changed();
        return;
    }
    state_ = State::Running;
    changed();
}

void Runs::launchJava(const RunConfiguration& config)
{
    if (throughKotlin && throughKotlin(config))
        return launchKotlin(config);
    if (!prepareJava) {
        line("Java programs run through JDT LS, which isn't set up.", false);
        ++runs_;
        state_ = State::Failed;
        changed();
        return;
    }
    line("Compiling " + config.mainClass + " with JDT LS…", false);
    state_ = State::Building;
    preparingJava_ = true;
    changed();
    const int generation = ++javaGeneration_;
    const std::string name = config.name;
    prepareJava(config, [this, generation, name](std::vector<std::string> command, std::string why) {
        if (generation != javaGeneration_ || state_ != State::Building)
            return;
        preparingJava_ = false;
        const RunConfiguration* config = find(name);
        if (!why.empty() || !config) {
            line(why.empty() ? "There's no configuration " + name + " any more." : why, false);
            ++runs_;
            state_ = State::Failed;
            changed();
            return;
        }
        for (std::string& arg : splitArguments(config->arguments))
            command.push_back(std::move(arg));
        // In its working folder, or the project's
        fs::path dir = config->workingDir.empty() ? cmake_.root() : fs::path(config->workingDir);
        if (dir.is_relative())
            dir = cmake_.root() / dir;
        startCommand(command, dir.lexically_normal(), parseEnvironment(config->environment));
    });
}

void Runs::launchKotlin(const RunConfiguration& config)
{
    if (!prepareKotlin) {
        line("Kotlin programs run through kotlin-lsp, which isn't set up.", false);
        ++runs_;
        state_ = State::Failed;
        changed();
        return;
    }
    line("Building and running " + config.mainClass + " through kotlin-lsp…", false);
    state_ = State::Building;
    preparingJava_ = true;
    changed();
    const int generation = ++javaGeneration_;
    prepareKotlin(config, false, [this, generation](int port, nlohmann::json launch, std::string why) {
        if (generation != javaGeneration_ || state_ != State::Building)
            return;
        preparingJava_ = false;
        if (!why.empty()) {
            line(why, false);
            ++runs_;
            state_ = State::Failed;
            changed();
            return;
        }
        startSession(port, std::move(launch));
    });
}

void Runs::startSession(int port, nlohmann::json launch)
{
    fs::path dir = launch.value("cwd", cmake_.root().string());
    parser_ = std::make_unique<BuildOutputParser>(dir);
    started_ = std::chrono::steady_clock::now();
    exitSeen_ = -1;
    const int generation = javaGeneration_;
    const std::weak_ptr<char> alive = alive_;
    DapClient::Options options;
    options.port = port;
    options.onEvent = [this, alive, generation](const std::string& name, const nlohmann::json& body) {
        app_.post([this, alive, generation, name, body] {
            if (!alive.expired() && generation == javaGeneration_ && dap_)
                sessionEvent(name, body);
        });
    };
    options.onExit = [this, alive, generation](bool expected) {
        app_.post([this, alive, generation, expected] {
            if (alive.expired() || generation != javaGeneration_ || expected || !dap_)
                return;
            // The adapter's connection closed without a word: what it said last stands
            sessionEvent("terminated", {{"final", true}});
        });
    };
    dap_ = DapClient::start(std::move(options));
    if (!dap_) {
        line("Couldn't connect to kotlin-lsp's debugger on port " + std::to_string(port) + ".", false);
        ++runs_;
        state_ = State::Failed;
        changed();
        return;
    }
    auto failed = [this, alive, generation](const std::string& why) {
        app_.post([this, alive, generation, why] {
            if (alive.expired() || generation != javaGeneration_ || !dap_)
                return;
            line("kotlin-lsp couldn't run it: " + why, false);
            endSession();
            ++runs_;
            state_ = State::Failed;
            changed();
        });
    };
    const std::string adapter = launch.value("type", std::string("intellij_jvm"));
    // Replies come on the session's reader thread: the launch is sent from the UI thread
    dap_->request("initialize", DapClient::initializeArguments(adapter),
                  [this, alive, generation, launch, failed](const nlohmann::json&) {
                      app_.post([this, alive, generation, launch, failed] {
                          if (!alive.expired() && generation == javaGeneration_ && dap_)
                              dap_->request("launch", launch, {}, failed);
                      });
                  },
                  failed);
}

void Runs::sessionEvent(const std::string& name, const nlohmann::json& body)
{
    if (name == "initialized") {
        // No breakpoints: it isn't debugging
        dap_->request("configurationDone", nlohmann::json::object());
    } else if (name == "output") {
        const std::string category = body.value("category", std::string("console"));
        if (category == "telemetry")
            return;
        partial_ += body.value("output", std::string());
        std::size_t newline;
        while ((newline = partial_.find('\n')) != std::string::npos) {
            std::string text = partial_.substr(0, newline);
            partial_.erase(0, newline + 1);
            if (!text.empty() && text.back() == '\r')
                text.pop_back();
            // The build's done and the program's starting: kotlin-lsp says "[Run] <module>.main"
            if (state_ == State::Building && text.starts_with("[Run] ")) {
                state_ = State::Running;
                changed();
            }
            // Its own words for what Runs says itself
            if (text.starts_with("Process finished with exit code "))
                continue;
            line(text);
        }
    } else if (name == "exited") {
        exitSeen_ = body.value("exitCode", 0);
    } else if (name == "terminated" && exitSeen_ < 0 && !body.value("final", false)) {
        // kotlin-lsp may say terminated before exited: the reply to a disconnect comes after anything it sent first
        const int generation = javaGeneration_;
        const std::weak_ptr<char> alive = alive_;
        auto done = [this, alive, generation](auto&&...) {
            app_.post([this, alive, generation] {
                if (!alive.expired() && generation == javaGeneration_ && dap_)
                    sessionEvent("terminated", {{"final", true}});
            });
        };
        dap_->request("disconnect", {{"terminateDebuggee", true}}, done, done);
    } else if (name == "terminated") {
        const int code = exitSeen_;
        endSession();
        if (code >= 0) {
            finish(code);
        } else {
            // Ended before the program did: the build failed, or the program couldn't start
            if (!partial_.empty()) {
                std::string rest;
                rest.swap(partial_);
                line(rest);
            }
            line("It didn't run: kotlin-lsp's build or launch failed (its output is above).", false);
            ++runs_;
            state_ = State::Failed;
            changed();
        }
    }
}

void Runs::endSession()
{
    if (!dap_)
        return;
    std::unique_ptr<DapClient> dap = std::move(dap_);
    // Ends the program as well as the session; the connection closes after
    dap->request("disconnect", {{"terminateDebuggee", true}});
    dap->stop();
}

void Runs::setJavaMains(const std::vector<JavaMainClass>& mains, const std::string& language)
{
    const std::vector<RunConfiguration> before = configs_;
    syncJavaConfigurations(configs_, mains, language);
    if (configs_ == before)
        return;
    if (selected_.empty() && !configs_.empty())
        selected_ = configs_.front().name;
    changed();
}

fs::path Runs::executable(const RunConfiguration& config, std::string& why) const
{
    const CMakeTarget* target = cmake_.model().target(config.target);
    if (!target || target->artifacts.empty()) {
        why = "There's no executable for " + config.target + ": reload the project.";
        return {};
    }
    // Its executable: a .pdb or import library may be listed beside it
    fs::path executable = target->artifacts.front();
    for (const fs::path& a : target->artifacts)
        if (a.extension() == ".exe" || a.extension().empty()) {
            executable = a;
            break;
        }
    std::error_code ec;
    if (!fs::is_regular_file(executable, ec)) {
        why = executable.string() + " hasn't been built.";
        return {};
    }
    return executable;
}

std::vector<std::pair<std::string, std::string>> Runs::environment(const RunConfiguration& config) const
{
    // The configuration's variables over the toolchain's (MSVC's PATH has its runtime libraries)
    Environment environment = cmake_.environment();
    for (auto& variable : parseEnvironment(config.environment))
        environment.push_back(std::move(variable));
    return environment;
}

void Runs::line(const std::string& text, bool parse)
{
    output_ += text;
    output_ += '\n';
    int index = -1;
    if (parse && parser_ && (state_ == State::Running || (dap_ && state_ == State::Building)))
        if (std::optional<BuildProblem> problem = parser_->line(text); (problem && !problem->file.empty()) ||
                                                                       (problem = parseFileReference(text, parser_->folder()))) {
            std::error_code ec;
            // Only what's there: "error: 3: bad" isn't a file
            if (fs::is_regular_file(problem->file, ec)) {
                index = int(problems_.size());
                problems_.push_back(std::move(*problem));
            }
        }
    if (onLine)
        onLine(text, index);
}

void Runs::finish(int exitCode)
{
    if (!partial_.empty()) {
        std::string rest;
        rest.swap(partial_);
        line(rest);
    }
    exitCode_ = exitCode;
    ++runs_;
    state_ = State::Exited;
    line("", false);
    line("Process finished with exit code " + std::to_string(exitCode), false);
    changed();
    if (onExited)
        onExited(exitCode);
}

bool Runs::input(const std::string& text)
{
    if (!acceptsInput())
        return false;
    output_ += text + "\n";
    if (onLine)
        onLine(text, -2); // -2: typed input, for the view to color
    return runner_->write(text + "\n");
}

void Runs::stop()
{
    if (dap_) {
        ++javaGeneration_;
        endSession();
        line("", false);
        line("Stopped.", false);
    } else if (state_ == State::Building && preparingJava_) {
        ++javaGeneration_;
        preparingJava_ = false;
        line("Stopped.", false);
    } else if (state_ == State::Building) {
        builds_.stop();
        line("Stopped.", false);
    } else if (state_ == State::Running) {
        runner_->stop();
        line("", false);
        line("Stopped.", false);
    } else {
        return;
    }
    ++runs_;
    state_ = State::Stopped;
    changed();
}

void Runs::reset()
{
    runner_->stop();
    endSession();
    ++javaGeneration_;
    preparingJava_ = false;
    state_ = State::Idle;
    configs_.clear();
    selected_.clear();
    current_.clear();
    output_.clear();
    partial_.clear();
    problems_.clear();
    if (onStart)
        onStart();
    changed();
}

} // namespace cm
