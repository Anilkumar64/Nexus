#include <nexus/runtime/thread_pool.hpp>

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace nexus::runtime {
namespace {

thread_local const ThreadPool* current_pool = nullptr;

} // namespace

std::jthread ThreadPool::launch_worker(Worker worker) {
    return std::jthread(std::move(worker));
}

ThreadPool::ThreadPool(std::size_t worker_count, const WorkerFactory& launch)
    : ThreadPool(Config{.worker_count = worker_count}, launch) {}

ThreadPool::ThreadPool(Config config, const WorkerFactory& launch) {
    if (config.worker_count == 0) {
        throw std::invalid_argument("ThreadPool needs at least one worker");
    }
    if (config.queue_capacity == 0) {
        throw std::invalid_argument("ThreadPool needs at least one queue slot");
    }
    jobs_.resize(config.queue_capacity);
    workers_.reserve(config.worker_count);
    for (std::size_t i = 0; i < config.worker_count; ++i) {
        workers_.push_back(launch([this](const std::stop_token& token) { run(token); }));
        if (!workers_.back().joinable()) {
            throw std::runtime_error("ThreadPool launcher returned an empty thread");
        }
    }
}

ThreadPool::~ThreadPool() {
    close_and_join();
}

ThreadPool::SubmitResult ThreadPool::try_submit(Job& job) {
    return enqueue(job, false);
}

ThreadPool::SubmitResult ThreadPool::wait_submit(Job& job) {
    return enqueue(job, true);
}

ThreadPool::SubmitResult ThreadPool::enqueue(Job& job, bool wait_for_space) {
    std::unique_lock lock(mutex_);
    if (!job) {
        ++rejected_;
        return SubmitResult::empty_job;
    }
    if (wait_for_space && current_pool != this && accepting_ && depth_ == jobs_.size()) {
        ++waiting_producers_;
        space_.wait(lock, [this] { return !accepting_ || depth_ < jobs_.size(); });
        --waiting_producers_;
    }
    if (!accepting_ || depth_ == jobs_.size()) {
        ++rejected_;
        return accepting_ ? SubmitResult::full : SubmitResult::stopped;
    }
    const auto tail = (head_ + depth_) % jobs_.size();
    jobs_[tail].swap(job);
    ++depth_;
    peak_depth_ = std::max(peak_depth_, depth_);
    lock.unlock();
    ready_.notify_one();
    return SubmitResult::accepted;
}

ThreadPool::QueueStats ThreadPool::queue_stats() const {
    std::lock_guard lock(mutex_);
    return {jobs_.size(), depth_, peak_depth_, waiting_producers_, rejected_};
}

void ThreadPool::run(const std::stop_token& token) {
    current_pool = this;
    for (;;) {
        Job job;
        bool wake_producer = false;
        {
            std::unique_lock lock(mutex_);
            // Even after a stop request, wait returns true while jobs remain.
            if (!ready_.wait(lock, token, [this] { return depth_ != 0; })) {
                break;
            }
            job.swap(jobs_[head_]);
            head_ = (head_ + 1) % jobs_.size();
            --depth_;
            wake_producer = waiting_producers_ != 0;
        }
        if (wake_producer) {
            space_.notify_one();
        }
        // Jobs can submit more work. Never invoke them under the queue mutex.
        try {
            job();
        } catch (...) {
            std::fputs("Nexus ThreadPool job threw an exception\n", stderr);
        }
    }
    current_pool = nullptr;
}

void ThreadPool::stop() {
    if (current_pool == this) {
        throw std::logic_error("A ThreadPool worker cannot join its own pool");
    }
    close_and_join();
}

void ThreadPool::close_and_join() {
    std::call_once(stopped_, [this] {
        {
            std::lock_guard lock(mutex_);
            accepting_ = false;
        }
        space_.notify_all();
        for (auto& worker : workers_) {
            worker.request_stop();
        }
        for (auto& worker : workers_) {
            worker.join();
        }
    });
}

} // namespace nexus::runtime
