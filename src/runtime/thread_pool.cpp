#include <nexus/runtime/thread_pool.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace nexus::runtime {
namespace {

thread_local const ThreadPool* current_pool = nullptr;
// Only explicitly cancellable submissions need an ID. A ticket must survive slot reuse
// without ever matching a different pool's slot.
std::atomic<std::uint64_t> next_id{1};

std::ptrdiff_t checked_worker_count(std::size_t count) {
    if (count == 0) {
        throw std::invalid_argument("ThreadPool needs at least one worker");
    }
    if (std::cmp_greater(count, std::latch::max())) {
        throw std::length_error("ThreadPool worker count exceeds the startup latch limit");
    }
    return static_cast<std::ptrdiff_t>(count);
}

} // namespace

std::jthread ThreadPool::launch_worker(Worker worker) {
    return std::jthread(std::move(worker));
}

ThreadPool::ThreadPool(std::size_t worker_count, const WorkerFactory& launch)
    : ThreadPool(Config{.worker_count = worker_count}, launch) {}

ThreadPool::ThreadPool(const Config& config, const WorkerFactory& launch)
    : urgent_burst_(config.urgent_burst),
      placement_ready_(checked_worker_count(config.worker_count)) {
    if (config.queue_capacity == 0) {
        throw std::invalid_argument("ThreadPool needs at least one queue slot");
    }
    if (urgent_burst_ == 0) {
        throw std::invalid_argument("ThreadPool needs a positive urgent burst limit");
    }
    slots_.resize(config.queue_capacity);
    for (auto& slot : slots_) {
        free_.push(slot);
    }
    if (config.worker_cpus.size() > config.worker_count) {
        std::fprintf(stderr, "Nexus ThreadPool ignoring CPU entries beyond %zu workers\n",
                     config.worker_count);
    }
    placements_.resize(config.worker_count);
    workers_.reserve(config.worker_count);
    for (std::size_t i = 0; i < config.worker_count; ++i) {
        if (i < config.worker_cpus.size()) {
            placements_[i].requested_cpu = config.worker_cpus[i];
        }
        workers_.push_back(launch([this, i](const std::stop_token& token) {
            configure_placement(i);
            placement_ready_.count_down();
            run(token);
        }));
        if (!workers_.back().joinable()) {
            throw std::runtime_error("ThreadPool launcher returned an empty thread");
        }
    }
}

ThreadPool::~ThreadPool() {
    close_and_join(StopMode::drain);
}

void ThreadPool::Queue::push(Slot& slot) {
    slot.prev = tail;
    slot.next = nullptr;
    if (tail) {
        tail->next = &slot;
    } else {
        head = &slot;
    }
    tail = &slot;
}

void ThreadPool::Queue::remove(Slot& slot) {
    if (slot.prev) {
        slot.prev->next = slot.next;
    } else {
        head = slot.next;
    }
    if (slot.next) {
        slot.next->prev = slot.prev;
    } else {
        tail = slot.prev;
    }
}

ThreadPool::Queue& ThreadPool::queue(Priority priority) {
    return priority == Priority::urgent ? urgent_ : routine_;
}

ThreadPool::Queue& ThreadPool::next_queue() {
    if (!routine_.head) {
        consecutive_urgent_ = 0;
        return urgent_;
    }
    if (urgent_.head && consecutive_urgent_ < urgent_burst_) {
        ++consecutive_urgent_;
        return urgent_;
    }
    consecutive_urgent_ = 0;
    return routine_;
}

ThreadPool::SubmitResult ThreadPool::enqueue(Job& job, Priority priority, bool wait_for_space,
                                             Ticket* ticket) {
    std::unique_lock lock(mutex_);
    if (!job) {
        ++rejected_;
        return SubmitResult::empty_job;
    }
    if (wait_for_space && current_pool != this && accepting_ && !free_.head) {
        ++waiting_producers_;
        space_.wait(lock, [this] { return !accepting_ || free_.head; });
        --waiting_producers_;
    }
    if (!accepting_ || !free_.head) {
        ++rejected_;
        return accepting_ ? SubmitResult::full : SubmitResult::stopped;
    }
    auto& slot = *free_.head;
    free_.remove(slot);
    slot.job.swap(job);
    if (ticket) {
        slot.id = next_id.fetch_add(1, std::memory_order_relaxed);
        ticket->id_ = slot.id;
        ticket->index_ = static_cast<std::size_t>(&slot - slots_.data());
        ticket->priority_ = priority;
    }
    queue(priority).push(slot);
    ++depth_;
    peak_depth_ = std::max(peak_depth_, depth_);
    lock.unlock();
    ready_.notify_one();
    return SubmitResult::accepted;
}

void ThreadPool::submit_or_throw(Job& job, Priority priority, Ticket* ticket) {
    const auto status = enqueue(job, priority, false, ticket);
    if (status != SubmitResult::accepted) {
        const auto error = status == SubmitResult::full ? std::errc::resource_unavailable_try_again
                                                        : std::errc::operation_canceled;
        throw std::system_error(std::make_error_code(error), "ThreadPool rejected task");
    }
}

// Both a worker and a controller must claim the slot under the same mutex.
void ThreadPool::take(Queue& source, Slot& slot, Job& job) {
    source.remove(slot);
    slot.job.swap(job);
    slot.id = 0;
    free_.push(slot);
    --depth_;
}

bool ThreadPool::cancel(const Ticket& ticket) {
    Job job;
    {
        std::lock_guard lock(mutex_);
        if (!accepting_ || !ticket.id_ || ticket.index_ >= slots_.size()) {
            return false;
        }
        auto& slot = slots_[ticket.index_];
        if (slot.id != ticket.id_) {
            return false;
        }
        take(queue(ticket.priority_), slot, job);
    }
    space_.notify_one();
    job.cancel();
    return true;
}

ThreadPool::QueueStats ThreadPool::queue_stats() const {
    std::lock_guard lock(mutex_);
    return {slots_.size(), depth_, peak_depth_, waiting_producers_, rejected_};
}

void ThreadPool::run(const std::stop_token& token) {
    current_pool = this;
    const auto task_token = task_stop_.get_token();
    for (;;) {
        Job job;
        bool wake_producer = false;
        {
            std::unique_lock lock(mutex_);
            // Even after a stop request, wait returns true while jobs remain.
            if (!ready_.wait(lock, token, [this] { return depth_ != 0; })) {
                break;
            }
            auto& source = next_queue();
            take(source, *source.head, job);
            wake_producer = waiting_producers_ != 0;
        }
        if (wake_producer) {
            space_.notify_one();
        }
        // Jobs can submit more work. Never invoke them under the queue mutex.
        try {
            job(task_token);
        } catch (...) {
            std::fputs("Nexus ThreadPool job threw an exception\n", stderr);
        }
    }
    current_pool = nullptr;
}

void ThreadPool::stop(StopMode mode) {
    if (current_pool == this) {
        throw std::logic_error("A ThreadPool worker cannot join its own pool");
    }
    close_and_join(mode);
}

void ThreadPool::close_and_join(StopMode mode) {
    std::call_once(stopped_, [this, mode] {
        Queue cancelled_urgent;
        Queue cancelled_routine;
        {
            std::lock_guard lock(mutex_);
            accepting_ = false;
            if (mode != StopMode::drain) {
                cancelled_urgent = std::exchange(urgent_, {});
                cancelled_routine = std::exchange(routine_, {});
                depth_ = 0;
            }
        }
        space_.notify_all();
        // No worker can reach the detached slots. Complete futures, release captures
        // and invoke stop callbacks without holding the queue mutex.
        for (auto* first : {cancelled_urgent.head, cancelled_routine.head}) {
            for (auto* slot = first; slot; slot = slot->next) {
                Job job;
                job.swap(slot->job);
                job.cancel();
            }
        }
        if (mode == StopMode::cooperative) {
            task_stop_.request_stop();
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
