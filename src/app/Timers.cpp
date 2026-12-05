#include "Timers.hpp"

#include <tmui/App.hpp>

namespace cm {

Timers::Timers(tmui::App& app) : app_(app), thread_([this] { run(); }) {}

Timers::~Timers()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        entries_.clear();
    }
    alive_.reset();
    wake_.notify_all();
    thread_.join();
}

int Timers::after(std::chrono::milliseconds delay, std::function<void()> task)
{
    std::lock_guard lock(mutex_);
    const int id = nextId_++;
    entries_[id] = {Clock::now() + delay, std::move(task)};
    wake_.notify_all();
    return id;
}

void Timers::cancel(int id)
{
    std::lock_guard lock(mutex_);
    entries_.erase(id);
    posted_.erase(id);
}

void Timers::restart(int& id, std::chrono::milliseconds delay, std::function<void()> task)
{
    cancel(id);
    id = after(delay, std::move(task));
}

void Timers::run()
{
    std::unique_lock lock(mutex_);
    while (!stopping_) {
        if (entries_.empty()) {
            wake_.wait(lock);
            continue;
        }
        auto next = entries_.begin();
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->second.due < next->second.due)
                next = it;
        if (Clock::now() < next->second.due) {
            wake_.wait_until(lock, next->second.due);
            continue;
        }
        const int id = next->first;
        std::function<void()> task = std::move(next->second.task);
        entries_.erase(next);
        posted_.insert(id);
        // Run on the UI thread, unless it was cancelled in the meantime (cancel happens there too)
        app_.post([this, id, task = std::move(task), alive = std::weak_ptr<char>(alive_)] {
            if (alive.expired())
                return;
            {
                std::lock_guard guard(mutex_);
                if (posted_.erase(id) == 0)
                    return;
            }
            task();
        });
    }
}

} // namespace cm
