#pragma once

#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <latch>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace nexus::runtime {

class ThreadPool {
    template <class F> static bool empty_callable(const F& fn) {
        if constexpr (std::is_pointer_v<F> || requires {
                          fn.operator bool();
                          fn == nullptr;
                      }) {
            return !fn;
        }
        return false;
    }

    template <class F> static decltype(auto) invoke(F& fn, const std::stop_token& token) {
        if constexpr (std::invocable<F&> && !std::same_as<F, Job>) {
            return std::invoke(fn);
        } else {
            return std::invoke(fn, token);
        }
    }

  public:
    enum class Priority : std::uint8_t { routine, urgent };
    enum class StopMode : std::uint8_t { drain, cancel_pending, cooperative };

    struct TaskCancelled : std::exception {
        const char* what() const noexcept override {
            return "ThreadPool task cancelled before execution";
        }
    };

    class Job {
      public:
        Job() = default;
        Job(std::nullptr_t) {}

        template <class F>
            requires(!std::same_as<std::remove_cvref_t<F>, Job> &&
                     (std::invocable<std::decay_t<F>&> ||
                      std::invocable<std::decay_t<F>&, const std::stop_token&>))
        Job(F&& fn) {
            if (!empty_callable(fn)) {
                action_ = [work = std::forward<F>(fn)](const std::stop_token* token) mutable {
                    if (token) {
                        invoke(work, *token);
                    }
                };
            }
        }

        explicit operator bool() const noexcept {
            return static_cast<bool>(action_);
        }
        bool operator==(std::nullptr_t) const noexcept {
            return !action_;
        }
        void swap(Job& other) noexcept {
            action_.swap(other.action_);
        }
        void operator()(const std::stop_token& token = {}) {
            action_(&token);
        }

      private:
        friend class ThreadPool;
        // A null token cancels a queued job. Only a packaged task has a result to deliver.
        void cancel() {
            action_(nullptr);
        }
        std::move_only_function<void(const std::stop_token*)> action_;
    };

    using Worker = std::function<void(const std::stop_token&)>;
    using WorkerFactory = std::function<std::jthread(Worker)>;

    template <class Result> struct Task {
        Job job;
        std::future<Result> future;
    };

    class Ticket {
        friend class ThreadPool;
        std::size_t index_{};
        std::uint64_t id_{};
        Priority priority_{};
    };

    template <class Result> struct Submission {
        Ticket ticket;
        std::future<Result> future;
    };

    struct Config {
        std::size_t worker_count{};
        std::size_t queue_capacity = 1024;
        std::size_t urgent_burst = 3;
        // Indexed by launch order. Missing entries and nullopt leave scheduling to Linux.
        std::vector<std::optional<int>> worker_cpus{};
    };

    struct WorkerPlacement {
        std::optional<int> requested_cpu;
        std::vector<int> effective_cpus;
        int observed_cpu = -1;
        std::error_code error;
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
    explicit ThreadPool(const Config& config, const WorkerFactory& launch = launch_worker);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;

    // Logical CPU IDs in the calling thread's current Linux affinity mask.
    [[nodiscard]] static std::vector<int> allowed_cpus();
    // Wait for all workers to sample their startup CPU before returning the report.
    [[nodiscard]] const std::vector<WorkerPlacement>& worker_placements() const {
        placement_ready_.wait();
        return placements_;
    }

    // Only acceptance takes ownership. Keep a named Job to retry after rejection.
    [[nodiscard]] SubmitResult try_submit(Job& job, Priority priority = Priority::routine) {
        return enqueue(job, priority, false);
    }
    [[nodiscard]] SubmitResult try_submit(Job&& job, Priority priority = Priority::routine) {
        return try_submit(job, priority);
    }
    // Wait for space or shutdown. A worker of this pool never waits on its own queue.
    [[nodiscard]] SubmitResult wait_submit(Job& job, Priority priority = Priority::routine) {
        return enqueue(job, priority, true);
    }
    [[nodiscard]] SubmitResult wait_submit(Job&& job, Priority priority = Priority::routine) {
        return wait_submit(job, priority);
    }
    // Boolean convenience for existing callers. Never waits for queue capacity.
    [[nodiscard]] bool submit(Job& job, Priority priority = Priority::routine) {
        return try_submit(job, priority) == SubmitResult::accepted;
    }
    [[nodiscard]] bool submit(Job&& job, Priority priority = Priority::routine) {
        return submit(job, priority);
    }
    [[nodiscard]] QueueStats queue_stats() const;

    // Prepare once when the caller wants to keep the job and future across retries.
    template <class Callable> [[nodiscard]] static auto make_task(Callable&& callable) {
        if (empty_callable(callable)) {
            throw std::invalid_argument("ThreadPool needs a nonempty callable");
        }
        struct Work {
            std::decay_t<Callable> fn;
            decltype(auto) operator()(const std::stop_token* token) {
                if (!token) {
                    throw TaskCancelled{};
                }
                return invoke(fn, *token);
            }
        };
        using Result = std::invoke_result_t<Work&, const std::stop_token*>;
        std::packaged_task<Result(const std::stop_token*)> task(
            Work{std::forward<Callable>(callable)});
        auto future = task.get_future();
        Job job;
        job.action_ = std::move(task);
        return Task<Result>{std::move(job), std::move(future)};
    }

    // Submission errors are synchronous. Only the future receives a task exception.
    template <class Callable>
    [[nodiscard]] auto submit_future(Callable&& callable, Priority priority = Priority::routine) {
        auto task = make_task(std::forward<Callable>(callable));
        submit_or_throw(task.job, priority);
        return std::move(task.future);
    }

    template <class Callable>
    [[nodiscard]] auto submit_cancellable(Callable&& callable,
                                          Priority priority = Priority::routine) {
        auto task = make_task(std::forward<Callable>(callable));
        Ticket ticket;
        submit_or_throw(task.job, priority, &ticket);
        return Submission{ticket, std::move(task.future)};
    }

    // Only a still-queued task can be cancelled. Success makes its future ready.
    [[nodiscard]] bool cancel(const Ticket& ticket);
    // Drain runs queued work. Both other modes cancel it. Cooperative also signals
    // running jobs via their stop tokens. The first call chooses the mode and all join.
    void stop(StopMode mode = StopMode::drain);

  private:
    struct Slot {
        Job job;
        Slot* next{};
        Slot* prev{};
        std::uint64_t id{};
    };
    struct Queue {
        Slot* head{};
        Slot* tail{};
        void push(Slot& slot);
        void remove(Slot& slot);
    };

    static std::jthread launch_worker(Worker worker);
    [[nodiscard]] SubmitResult enqueue(Job& job, Priority priority, bool wait_for_space,
                                       Ticket* ticket = nullptr);
    void submit_or_throw(Job& job, Priority priority, Ticket* ticket = nullptr);
    Queue& queue(Priority priority);
    Queue& next_queue();
    void take(Queue& queue, Slot& slot, Job& job);
    void configure_placement(std::size_t index) noexcept;
    void run(const std::stop_token& token);
    void close_and_join(StopMode mode);

    mutable std::mutex mutex_;
    std::condition_variable_any ready_;
    std::condition_variable space_;
    // Slots stay at fixed addresses and belong to exactly one of these lists.
    std::vector<Slot> slots_;
    Queue free_;
    Queue routine_;
    Queue urgent_;
    const std::size_t urgent_burst_;
    std::size_t consecutive_urgent_ = 0;
    std::size_t depth_ = 0;
    std::size_t peak_depth_ = 0;
    std::size_t waiting_producers_ = 0;
    std::uint64_t rejected_ = 0;
    bool accepting_ = true;
    std::stop_source task_stop_;
    std::once_flag stopped_;
    std::vector<WorkerPlacement> placements_;
    std::latch placement_ready_;
    // Destroy first on partial startup so the queue and condition variable outlive every join.
    std::vector<std::jthread> workers_;
};

} // namespace nexus::runtime
