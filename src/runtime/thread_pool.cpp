#include <nexus/runtime/thread_pool.hpp>

#include <cstdio>
#include <stdexcept>
#include <utility>

namespace nexus::runtime {
namespace {

thread_local const ThreadPool* current_pool = nullptr;

} // namespace

ThreadPool::ThreadPool(std::size_t worker_count)
    : ThreadPool(worker_count, [](Worker worker) { return std::jthread(std::move(worker)); }) {}

ThreadPool::ThreadPool(std::size_t worker_count, const WorkerFactory& launch) {
    if (worker_count == 0) {
        throw std::invalid_argument("ThreadPool needs at least one worker");
    }
    workers_.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i) {
        workers_.push_back(launch([this](const std::stop_token& token) { run(token); }));
        if (!workers_.back().joinable()) {
            throw std::runtime_error("ThreadPool launcher returned an empty thread");
        }
    }
}

ThreadPool::~ThreadPool() {
    close_and_join();
}

bool ThreadPool::submit(Job job) {
    if (!job) {
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (!accepting_) {
            return false;
        }
        jobs_.push(std::move(job));
    }
    ready_.notify_one();
    return true;
}

void ThreadPool::run(const std::stop_token& token) {
    current_pool = this;
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            // Even after a stop request, wait returns true while jobs remain.
            if (!ready_.wait(lock, token, [this] { return !jobs_.empty(); })) {
                break;
            }
            job = std::move(jobs_.front());
            jobs_.pop();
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
        for (auto& worker : workers_) {
            worker.request_stop();
        }
        for (auto& worker : workers_) {
            worker.join();
        }
    });
}

} // namespace nexus::runtime
