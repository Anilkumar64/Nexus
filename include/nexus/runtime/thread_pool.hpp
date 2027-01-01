#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <stop_token>
#include <thread>
#include <vector>

namespace nexus::runtime {

class ThreadPool {
  public:
    using Job = std::move_only_function<void()>;
    using Worker = std::function<void(const std::stop_token&)>;
    using WorkerFactory = std::function<std::jthread(Worker)>;

    explicit ThreadPool(std::size_t worker_count);
    // A custom launcher must run the worker with its jthread's stop token or throw.
    ThreadPool(std::size_t worker_count, const WorkerFactory& launch);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;

    // A true result guarantees one invocation. Empty jobs and closed pools return false.
    [[nodiscard]] bool submit(Job job);

    // Reject new submissions, drain accepted jobs and join. Call from outside this pool.
    void stop();

  private:
    void run(const std::stop_token& token);
    void close_and_join();

    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::queue<Job> jobs_;
    bool accepting_ = true;
    std::once_flag stopped_;
    // Destroy first on partial startup so the queue and condition variable outlive every join.
    std::vector<std::jthread> workers_;
};

} // namespace nexus::runtime
