#pragma once

// Delayed tasks for the UI thread: after(250ms, task) runs task on the UI thread (through tmui::App::post) once the
// time is up, unless cancelled first. One thread sleeps until the next one is due. The kit has no timers yet.

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace tmui {
class App;
}

namespace cm {

class Timers {
public:
    using Clock = std::chrono::steady_clock;

    explicit Timers(tmui::App& app);
    ~Timers();
    Timers(const Timers&) = delete;
    Timers& operator=(const Timers&) = delete;

    /** Runs [task] on the UI thread after [delay]; returns an id for cancel */
    int after(std::chrono::milliseconds delay, std::function<void()> task);
    /** Drops a task that hasn't run yet; a no-op for 0 or one that already ran */
    void cancel(int id);
    /** Cancels [id] if set, then starts [task] after [delay], keeping the new id in [id]: a debounce */
    void restart(int& id, std::chrono::milliseconds delay, std::function<void()> task);

private:
    struct Entry {
        Clock::time_point due;
        std::function<void()> task;
    };
    void run();

    tmui::App& app_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::map<int, Entry> entries_;
    /** Due and posted to the UI thread, not run yet */
    std::set<int> posted_;
    int nextId_ = 1;
    bool stopping_ = false;
    /** Tasks posted to the UI thread check this, so none runs after the Timers are gone */
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
    std::thread thread_;
};

} // namespace cm
