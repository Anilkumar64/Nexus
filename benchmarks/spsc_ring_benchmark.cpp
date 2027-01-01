#include <nexus/runtime/spsc_ring.hpp>
#include <nexus/runtime/thread_pool.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using nexus::runtime::ThreadPool;
using Job = ThreadPool::Job;
using Clock = std::chrono::steady_clock;
constexpr std::size_t capacity = 1024;
constexpr std::uint64_t transfers = 1'000'000;
using AtomicRing = nexus::runtime::SpscRing<Job, capacity>;

// Isolate the synchronization cost with the same storage and retry policy.
class MutexRing {
  public:
    bool try_push(Job&& job) {
        std::lock_guard lock(mutex_);
        const auto next = write_ == capacity ? 0 : write_ + 1;
        if (next == read_) {
            return false;
        }
        slots_[write_].emplace(std::move(job));
        write_ = next;
        return true;
    }

    std::optional<Job> try_pop() {
        std::lock_guard lock(mutex_);
        if (read_ == write_) {
            return std::nullopt;
        }
        auto value = std::move(slots_[read_]);
        slots_[read_].reset();
        read_ = read_ == capacity ? 0 : read_ + 1;
        return value;
    }

  private:
    std::array<std::optional<Job>, capacity + 1> slots_{};
    std::mutex mutex_;
    std::size_t read_ = 0;
    std::size_t write_ = 0;
};

// Select the actual worker queue instead of a dedicated ring.
struct PoolQueue {};

struct Sequence {
    std::uint64_t received = 0;
    bool ordered = true;
};

bool send_sequence(auto push, Sequence& sequence, Clock::time_point deadline) {
    for (std::uint64_t id = 0; id < transfers; ++id) {
        Job job = [id, &sequence] {
            sequence.ordered &= sequence.received == id;
            ++sequence.received;
        };
        while (!push(job)) {
            if (Clock::now() >= deadline) {
                return false;
            }
            std::this_thread::yield();
        }
    }
    return true;
}

void consume_sequence(auto& ring, Clock::time_point deadline) {
    for (std::uint64_t i = 0; i < transfers;) {
        if (auto job = ring.try_pop()) {
            (*job)();
            ++i;
        } else if (Clock::now() >= deadline) {
            return;
        } else {
            std::this_thread::yield();
        }
    }
}

template <class Channel> void BM_SequenceTransfer(benchmark::State& state) {
    std::vector<int> cpus;
    try {
        cpus = ThreadPool::allowed_cpus();
    } catch (const std::system_error& error) {
        state.SkipWithError(error.what());
        return;
    }
    if (cpus.empty()) {
        state.SkipWithError("No allowed CPUs");
        return;
    }
    const int from = cpus.front();
    const int to = cpus.size() > 1 ? cpus[1] : from;
    // Join both workers before destroying anything their jobs reference.
    Channel channel;
    Sequence sequence;
    ThreadPool consumer({.worker_count = 1, .queue_capacity = capacity, .worker_cpus = {to}});
    ThreadPool producer({.worker_count = 1, .worker_cpus = {from}});
    const auto& sender = producer.worker_placements().front();
    const auto& receiver = consumer.worker_placements().front();
    if (sender.error || receiver.error || sender.observed_cpu != from ||
        receiver.observed_cpu != to || sender.effective_cpus != std::vector<int>{from} ||
        receiver.effective_cpus != std::vector<int>{to}) {
        state.SkipWithError("Could not verify producer and consumer placement");
        return;
    }
    state.SetLabel("producer=" + std::to_string(from) + " consumer=" + std::to_string(to));
    if constexpr (std::same_as<Channel, AtomicRing>) {
        state.counters["indices_lock_free"] = channel.is_lock_free() ? 1 : 0;
    }

    for ([[maybe_unused]] auto _ : state) {
        sequence = {};
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        auto done = ThreadPool::make_task([&] { return sequence; });
        auto sent = ThreadPool::make_task([&, deadline] {
            auto push = [&](Job& job) {
                if constexpr (std::same_as<Channel, PoolQueue>) {
                    return consumer.try_submit(job) == ThreadPool::SubmitResult::accepted;
                } else {
                    return channel.try_push(std::move(job));
                }
            };
            return send_sequence(push, sequence, deadline);
        });
        if constexpr (!std::same_as<Channel, PoolQueue>) {
            if (!consumer.submit([&, deadline] { consume_sequence(channel, deadline); })) {
                state.SkipWithError("Could not start the dedicated consumer");
                return;
            }
        }
        if (!producer.submit(sent.job) || !sent.future.get()) {
            state.SkipWithError("Producer failed to send the full sequence");
            return;
        }
        // With one FIFO worker this marker runs after the consumer loop or the
        // last submitted job. Never read the consumer's counters before then.
        if (consumer.wait_submit(done.job) != ThreadPool::SubmitResult::accepted) {
            state.SkipWithError("Could not enqueue the completion marker");
            return;
        }
        const auto result = done.future.get();
        if (!result.ordered || result.received != transfers) {
            state.SkipWithError("Missing, duplicate or out-of-order sequence number");
            return;
        }
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(transfers));
}

BENCHMARK_TEMPLATE(BM_SequenceTransfer, MutexRing)->Iterations(1)->UseRealTime();
BENCHMARK_TEMPLATE(BM_SequenceTransfer, AtomicRing)->Iterations(1)->UseRealTime();
BENCHMARK_TEMPLATE(BM_SequenceTransfer, PoolQueue)->Iterations(1)->UseRealTime();

} // namespace
