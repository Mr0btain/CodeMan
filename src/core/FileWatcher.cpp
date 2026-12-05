#include "FileWatcher.hpp"

#include <efsw/efsw.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

namespace cm {

namespace fs = std::filesystem;

struct FileWatcher::Impl : efsw::FileWatchListener {
    efsw::FileWatcher watcher;
    efsw::WatchID id = 0;
    Poster post;
    Handler handler;

    std::mutex mutex;
    std::condition_variable wake;
    std::set<fs::path> changed;
    bool stopping = false;
    std::thread batcher;
    std::shared_ptr<char> alive = std::make_shared<char>(0);

    void handleFileAction(efsw::WatchID, const std::string& dir, const std::string& filename, efsw::Action,
                          const std::string& oldFilename) override
    {
        {
            std::lock_guard lock(mutex);
            fs::path folder = fs::path(dir).lexically_normal();
            if (!folder.has_filename())
                folder = folder.parent_path();
            changed.insert(folder);
            // A renamed or new folder: its own contents are new too
            changed.insert((fs::path(dir) / filename).lexically_normal());
            if (!oldFilename.empty())
                changed.insert((fs::path(dir) / oldFilename).lexically_normal());
        }
        wake.notify_one();
    }

    /** Waits for a quiet moment (100 ms without changes), then hands the batch over */
    void run()
    {
        std::unique_lock lock(mutex);
        while (!stopping) {
            wake.wait(lock, [&] { return stopping || !changed.empty(); });
            if (stopping)
                break;
            std::size_t seen = 0;
            while (!stopping && changed.size() != seen) {
                seen = changed.size();
                wake.wait_for(lock, std::chrono::milliseconds(100));
            }
            std::set<fs::path> batch;
            batch.swap(changed);
            lock.unlock();
            post([batch = std::move(batch), alive = std::weak_ptr<char>(alive), this] {
                if (!alive.expired())
                    handler(batch);
            });
            lock.lock();
        }
    }
};

std::unique_ptr<FileWatcher> FileWatcher::start(const fs::path& root, Poster post, Handler handler)
{
    auto impl = std::make_unique<Impl>();
    impl->post = std::move(post);
    impl->handler = std::move(handler);
    impl->id = impl->watcher.addWatch(root.string(), impl.get(), true);
    if (impl->id < 0) {
        std::fprintf(stderr, "watcher: can't watch %s: %s\n", root.string().c_str(), efsw::Errors::Log::getLastErrorLog().c_str());
        return nullptr;
    }
    impl->watcher.watch();
    Impl* raw = impl.get();
    impl->batcher = std::thread([raw] { raw->run(); });
    return std::unique_ptr<FileWatcher>(new FileWatcher(std::move(impl)));
}

FileWatcher::FileWatcher(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

FileWatcher::~FileWatcher()
{
    impl_->watcher.removeWatch(impl_->id);
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stopping = true;
    }
    impl_->wake.notify_all();
    impl_->batcher.join();
}

} // namespace cm
