#include "moonlite/core/job_system.hpp"

#include <algorithm>

namespace moonlite {

JobSystem::JobSystem(uint32_t worker_count, bool single_threaded) noexcept
    : single_threaded_(single_threaded || MOONLITE_SINGLE_THREADED) {
    if (single_threaded_) {
        return;
    }
    uint32_t count = worker_count;
    if (count == 0) {
        const uint32_t hw = std::thread::hardware_concurrency();
        count = hw > 1 ? hw - 1 : 1;
    }
    workers_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
}

JobSystem::~JobSystem() noexcept {
    if (!workers_.empty()) {
        {
            std::lock_guard lock(queue_mutex_);
            stop_ = true;
        }
        queue_cv_.notify_all();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }
}

void JobSystem::dispatch(std::function<void()> fn, JobCounter* counter) noexcept {
    if (single_threaded_ || workers_.empty()) {
        if (counter) {
            counter->remaining.fetch_add(1, std::memory_order_relaxed);
        }
        fn();
        if (counter) {
            std::lock_guard lock(counter->mutex);
            if (counter->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                counter->cv.notify_all();
            }
        }
        return;
    }

    if (counter) {
        counter->remaining.fetch_add(1, std::memory_order_release);
    }
    {
        std::lock_guard lock(queue_mutex_);
        queue_.emplace(std::move(fn), counter);
    }
    queue_cv_.notify_one();
}

void JobSystem::parallel_for(uint32_t count, uint32_t batch_size,
                             const std::function<void(uint32_t, uint32_t)>& fn) noexcept {
    if (count == 0) return;
    if (batch_size == 0) batch_size = 1;
    if (single_threaded_ || workers_.empty() || count <= batch_size) {
        fn(0, count);
        return;
    }

    JobCounter counter;
    for (uint32_t begin = 0; begin < count; begin += batch_size) {
        const uint32_t end = std::min(begin + batch_size, count);
        dispatch([&fn, begin, end] { fn(begin, end); }, &counter);
    }
    counter.wait();
}

void JobSystem::worker_loop() noexcept {
    while (true) {
        std::pair<std::function<void()>, JobCounter*> job;
        {
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty()) {
                return;
            }
            job = std::move(queue_.front());
            queue_.pop();
        }
        job.first();
        if (job.second) {
            std::lock_guard lock(job.second->mutex);
            if (job.second->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                job.second->cv.notify_all();
            }
        }
    }
}

} // namespace moonlite
