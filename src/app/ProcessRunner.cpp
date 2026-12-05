#include "ProcessRunner.hpp"

#include "core/Process.hpp"

#include <tmui/App.hpp>

namespace cm {

ProcessRunner::ProcessRunner(tmui::App& app) : app_(app) {}

ProcessRunner::~ProcessRunner()
{
    alive_.reset();
    join();
}

void ProcessRunner::join()
{
    if (!worker_.joinable())
        return;
    if (process_)
        process_->terminate(); // its output ends, and the worker's wait() returns
    worker_.join();
    process_.reset();
}

bool ProcessRunner::start(const std::vector<std::string>& command, const std::filesystem::path& workingDir,
                          const std::vector<std::pair<std::string, std::string>>& environment)
{
    stop();
    std::shared_ptr<Process> process(Process::start(command, ProcessOptions{.workingDir = workingDir.string(),
                                                                            .mergeErrors = true,
                                                                            .tree = true,
                                                                            .environment = environment})
                                         .release());
    if (!process)
        return false;
    process_ = process;
    running_ = true;
    const int generation = ++generation_;
    const std::weak_ptr<char> alive = alive_;
    worker_ = std::thread([this, alive, process, generation] {
        auto post = [&](std::function<void()> work) {
            app_.post([this, alive, generation, work = std::move(work)] {
                if (!alive.expired() && generation == generation_)
                    work();
            });
        };
        char buffer[8192];
        while (const std::size_t n = process->read(buffer, sizeof buffer)) {
            std::string chunk(buffer, n);
            post([this, chunk = std::move(chunk)] {
                if (onOutput)
                    onOutput(chunk);
            });
        }
        const int code = process->wait();
        post([this, code] {
            if (worker_.joinable())
                worker_.join(); // it posted this as its last act
            process_.reset();
            running_ = false;
            if (onExit)
                onExit(code);
        });
    });
    return true;
}

bool ProcessRunner::write(const std::string& text)
{
    // The UI thread writes while the worker reads: different pipes
    return running_ && process_ && process_->write(text);
}

void ProcessRunner::stop()
{
    join();
    ++generation_; // what the stopped run posts is dropped
    running_ = false;
}

std::string showCommand(const std::vector<std::string>& command)
{
    std::string shown = "$";
    for (const std::string& arg : command)
        shown += " " + (arg.find(' ') == std::string::npos && !arg.empty() ? arg : "\"" + arg + "\"");
    return shown;
}

} // namespace cm
