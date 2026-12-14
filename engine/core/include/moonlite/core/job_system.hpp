#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace moonlite {

struct JobCounter {
    std::atomic<uint32_t> remaining{0};
    std::mutex mutex;
    std::condition_variable cv;

    void wait() noexcept {
        std::unique_lock lock(mutex);
        cv.wait(lock, [&] { return remaining.load(std::memory_order_acquire) == 0; });
    }
};

// Worker Thread Pool (mandatory baseline in production; single-threaded switch for debug/tests)
class JobSystem {
public:
    explicit JobSystem(uint32_t worker_count = 0, bool single_threaded = false) noexcept;
    ~JobSystem() noexcept;

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    void dispatch(std::function<void()> fn, JobCounter* counter = nullptr) noexcept;
    void parallel_for(uint32_t count, uint32_t batch_size, const std::function<void(uint32_t begin, uint32_t end)>& fn) noexcept;

    uint32_t worker_count() const noexcept { return static_cast<uint32_t>(workers_.size()); }
    bool is_single_threaded() const noexcept { return single_threaded_; }

private:
    void worker_loop() noexcept;

    std::vector<std::thread> workers_;
    std::queue<std::pair<std::function<void()>, JobCounter*>> queue_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    bool stop_{false};
    bool single_threaded_{false};
};

} // namespace moonlite
