#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace nexus::runtime {

class ThreadPool {
  public:
    using Job = std::move_only_function<void()>;
    using Worker = std::function<void(const std::stop_token&)>;
    using WorkerFactory = std::function<std::jthread(Worker)>;

    template <class Result> struct Task {
        Job job;
        std::future<Result> future;
    };

    struct Config {
        std::size_t worker_count{};
        std::size_t queue_capacity = 1024;
    };

    enum class SubmitResult : std::uint8_t { accepted, full, stopped, empty_job };
    struct QueueStats {
        std::size_t capacity;
        std::size_t depth;
        std::size_t peak_depth;
        std::size_t waiting_producers;
        std::uint64_t rejected;
    };

    // A custom launcher must run the worker with its jthread's stop token or throw.
    explicit ThreadPool(std::size_t worker_count, const WorkerFactory& launch = launch_worker);
    explicit ThreadPool(Config config, const WorkerFactory& launch = launch_worker);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;

    // Only acceptance takes ownership. Keep a named Job to retry after rejection.
    [[nodiscard]] SubmitResult try_submit(Job& job);
    [[nodiscard]] SubmitResult try_submit(Job&& job) {
        return try_submit(job);
    }
    // Wait for space or shutdown. A worker of this pool never waits on its own queue.
    [[nodiscard]] SubmitResult wait_submit(Job& job);
    [[nodiscard]] SubmitResult wait_submit(Job&& job) {
        return wait_submit(job);
    }
    // Boolean convenience for existing callers. Never waits for queue capacity.
    [[nodiscard]] bool submit(Job& job) {
        return try_submit(job) == SubmitResult::accepted;
    }
    [[nodiscard]] bool submit(Job&& job) {
        return submit(job);
    }
    [[nodiscard]] QueueStats queue_stats() const;

    // Prepare once when the caller wants to keep the job and future across retries.
    template <class Callable> [[nodiscard]] static auto make_task(Callable&& callable) {
        using Result = std::invoke_result_t<std::decay_t<Callable>&>;
        if constexpr (std::is_pointer_v<std::remove_cvref_t<Callable>> || requires {
                          callable.operator bool();
                          callable == nullptr;
                      }) {
            if (!callable) {
                throw std::invalid_argument("ThreadPool needs a nonempty callable");
            }
        }
        std::packaged_task<Result()> task(std::forward<Callable>(callable));
        auto future = task.get_future();
        return Task<Result>{Job{std::move(task)}, std::move(future)};
    }

    // Submission errors are synchronous. Only the future receives a task exception.
    template <class Callable> [[nodiscard]] auto submit_future(Callable&& callable) {
        auto task = make_task(std::forward<Callable>(callable));
        const auto status = try_submit(task.job);
        if (status != SubmitResult::accepted) {
            const auto error = status == SubmitResult::full
                                   ? std::errc::resource_unavailable_try_again
                                   : std::errc::operation_canceled;
            throw std::system_error(std::make_error_code(error), "ThreadPool rejected task");
        }
        return std::move(task.future);
    }

    // Reject new submissions, drain accepted jobs and join. Call from outside this pool.
    void stop();

  private:
    static std::jthread launch_worker(Worker worker);
    [[nodiscard]] SubmitResult enqueue(Job& job, bool wait_for_space);
    void run(const std::stop_token& token);
    void close_and_join();

    mutable std::mutex mutex_;
    std::condition_variable_any ready_;
    std::condition_variable space_;
    // The live FIFO starts at head_ and wraps around the preallocated slots.
    std::vector<Job> jobs_;
    std::size_t head_ = 0;
    std::size_t depth_ = 0;
    std::size_t peak_depth_ = 0;
    std::size_t waiting_producers_ = 0;
    std::uint64_t rejected_ = 0;
    bool accepting_ = true;
    std::once_flag stopped_;
    // Destroy first on partial startup so the queue and condition variable outlive every join.
    std::vector<std::jthread> workers_;
};

} // namespace nexus::runtime
