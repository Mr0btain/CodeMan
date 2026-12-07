#include "Builds.hpp"

#include "CMakeProjects.hpp"
#include "ProcessRunner.hpp"
#include "project/Make.hpp"

#include <algorithm>
#include <cstdio>
#include <thread>

namespace cm {

namespace {

std::string plural(int n, const char* word)
{
    return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
}

} // namespace

Builds::Builds(tmui::App& app, CMakeProjects& cmake) : app_(app), cmake_(cmake), runner_(std::make_unique<ProcessRunner>(app))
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

Builds::~Builds() = default;

void Builds::setTarget(const std::string& target)
{
    if (target == target_)
        return;
    target_ = target;
    if (onChange)
        onChange();
}

std::vector<const CMakeTarget*> Builds::targets() const
{
    std::vector<const CMakeTarget*> out;
    for (const CMakeTarget& t : cmake_.model().targets)
        if (t.type != "INTERFACE_LIBRARY")
            out.push_back(&t);
    std::stable_sort(out.begin(), out.end(), [](const CMakeTarget* a, const CMakeTarget* b) {
        return (a->type == "EXECUTABLE") > (b->type == "EXECUTABLE");
    });
    return out;
}

void Builds::setState(State state)
{
    state_ = state;
    if (onChange)
        onChange();
}

bool Builds::build(const std::string& target, BuildAction action)
{
    auto refuse = [&](const std::string& why) {
        if (onMessage)
            onMessage(why);
        return false;
    };
    switch (cmake_.state()) {
    case CMakeProjects::State::None:
        return refuse("Only CMake and Makefile projects can be built");
    case CMakeProjects::State::Untrusted:
        return refuse("Building runs this project's code. " + cmake_.trustHint());
    default:
        break;
    }
    runner_->stop();
    building_ = target;
    action_ = action;
    const std::string what = target.empty() ? "all targets" : target;
    title_ = action == BuildAction::Clean ? "Clean" : (action == BuildAction::Rebuild ? "Rebuild " : "Build ") + what;
    output_.clear();
    partial_.clear();
    problems_.clear();
    errors_ = warnings_ = 0;
    if (onStart)
        onStart();
    if (cmake_.state() == CMakeProjects::State::Failed)
        cmake_.reload();
    if (cmake_.busy()) {
        line(cmake_.kind() == CMakeProjects::Kind::Makefile ? "Waiting for make to read the Makefile…"
                                                            : "Waiting for CMake to configure the project…");
        setState(State::Waiting);
        return true;
    }
    run();
    return true;
}

bool Builds::runCommand(const std::string& title, const std::vector<std::string>& command, const std::filesystem::path& folder,
                        const std::vector<std::pair<std::string, std::string>>& environment)
{
    runner_->stop();
    building_.clear();
    title_ = title;
    output_.clear();
    partial_.clear();
    problems_.clear();
    errors_ = warnings_ = 0;
    if (onStart)
        onStart();
    parser_ = std::make_unique<BuildOutputParser>(folder);
    line(showCommand(command));
    started_ = std::chrono::steady_clock::now();
    if (!runner_->start(command, folder, environment)) {
        line(command.front() + " didn't start");
        ++runs_;
        setState(State::Failed);
        if (onFinished)
            onFinished(false);
        return false;
    }
    setState(State::Building);
    return true;
}

void Builds::cmakeChanged()
{
    if (state_ != State::Waiting || cmake_.busy())
        return;
    if (cmake_.state() == CMakeProjects::State::Ready) {
        run();
        return;
    }
    line(cmake_.kind() == CMakeProjects::Kind::Makefile
             ? "make couldn't read the Makefile, so the project wasn't built. Its output is in the Makefile window."
             : "CMake couldn't configure the project, so it wasn't built. Its output is in the CMake window.");
    ++runs_;
    setState(State::Failed);
    if (onFinished)
        onFinished(false);
}

void Builds::run()
{
    const CMakeProfile* profile = cmake_.profile();
    if (!profile) {
        setState(State::Failed);
        return;
    }
    const CMakeModel& model = cmake_.model();
    const std::vector<std::string> command =
        cmake_.kind() == CMakeProjects::Kind::Makefile
            ? makeBuildCommand(cmake_.makeProgram(), building_, action_, int(std::thread::hardware_concurrency()))
            : cmakeBuildCommand(cmake_.program(), profile->buildDir, building_, action_, model.generator, model.configuration);
    parser_ = std::make_unique<BuildOutputParser>(profile->buildDir);
    line(showCommand(command));
    started_ = std::chrono::steady_clock::now();
    if (!runner_->start(command, profile->buildDir, cmake_.environment())) {
        line(command.front() + " didn't start");
        ++runs_;
        setState(State::Failed);
        if (onFinished)
            onFinished(false);
        return;
    }
    setState(State::Building);
}

void Builds::line(const std::string& text)
{
    output_ += text;
    output_ += '\n';
    int index = -1;
    if (parser_ && state_ == State::Building)
        if (std::optional<BuildProblem> problem = parser_->line(text)) {
            errors_ += problem->severity == BuildProblem::Severity::Error;
            warnings_ += problem->severity == BuildProblem::Severity::Warning;
            index = int(problems_.size());
            problems_.push_back(std::move(*problem));
        }
    if (onLine)
        onLine(text, index);
}

void Builds::finish(int exitCode)
{
    if (!partial_.empty()) {
        std::string rest;
        rest.swap(partial_);
        line(rest);
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
    char time[32];
    std::snprintf(time, sizeof time, "%.1f s", seconds);
    const bool ok = exitCode == 0;
    const std::string counts = plural(errors_, "error") + ", " + plural(warnings_, "warning");
    ++runs_;
    state_ = ok ? State::Succeeded : State::Failed; // the line below isn't parsed
    line("");
    line(ok ? title_ + " finished in " + time + ": " + counts + "."
            : title_ + " failed in " + time + " (exit code " + std::to_string(exitCode) + "): " + counts + ".");
    if (onChange)
        onChange();
    if (onFinished)
        onFinished(ok);
}

void Builds::stop()
{
    if (!busy())
        return;
    runner_->stop();
    line("");
    line("Stopped.");
    setState(State::Stopped);
}

void Builds::reset()
{
    runner_->stop();
    state_ = State::Idle;
    target_.clear();
    title_.clear();
    output_.clear();
    partial_.clear();
    problems_.clear();
    errors_ = warnings_ = 0;
    if (onStart)
        onStart();
    if (onChange)
        onChange();
}

} // namespace cm
