#include "packet_batch.hpp"

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdint>
#include <optional>

namespace nexus::benchmarks {
namespace {

template <class Allocator> void BM_PacketSetup(benchmark::State& state) {
    using Clock = std::chrono::steady_clock;
    constexpr std::size_t group_size = 16;
    const auto bytes = static_cast<std::size_t>(state.range(0));
    double total_ns = 0;
    for ([[maybe_unused]] auto _ : state) {
        // Share one clock interval across constructors. Destruction happens after it.
        std::array<std::optional<Allocator>, group_size> workers{};
        const auto start = Clock::now();
        for (auto& worker : workers) {
            worker.emplace(bytes);
        }
        benchmark::DoNotOptimize(workers);
        const auto elapsed = Clock::now() - start;
        state.SetIterationTime(std::chrono::duration<double>(elapsed).count());
        total_ns += std::chrono::duration<double, std::nano>(elapsed).count();
    }
    const auto setups = static_cast<double>(state.iterations()) * group_size;
    state.counters["ns_per_setup"] = total_ns / setups;
}

template <class Allocator> void BM_PacketBatch(benchmark::State& state) {
    const auto bytes = static_cast<std::size_t>(state.range(0));
    Allocator allocator{bytes};
    const auto observe = [](Blocks& blocks) {
        benchmark::DoNotOptimize(blocks);
        benchmark::ClobberMemory();
    };
    if (!run_batch(allocator, observe)) {
        state.SkipWithError("Packet warm-up failed");
        return;
    }
    for ([[maybe_unused]] auto _ : state) {
        if (!run_batch(allocator, observe)) {
            state.SkipWithError("Packet allocation, checksum or reclamation failed");
            return;
        }
    }
    const auto packets = state.iterations() * static_cast<std::int64_t>(batch_size);
    state.SetItemsProcessed(packets);
    state.SetBytesProcessed(packets * state.range(0));
}

void packet_sizes(benchmark::Benchmark* benchmark) {
    for (const auto bytes : block_sizes) {
        benchmark->Arg(static_cast<std::int64_t>(bytes));
    }
}

BENCHMARK_TEMPLATE(BM_PacketSetup, Pool)->Apply(packet_sizes)->UseManualTime();
BENCHMARK_TEMPLATE(BM_PacketSetup, Arena)->Apply(packet_sizes)->UseManualTime();
BENCHMARK_TEMPLATE(BM_PacketBatch, Pool)->Apply(packet_sizes)->UseRealTime();
BENCHMARK_TEMPLATE(BM_PacketBatch, Arena)->Apply(packet_sizes)->UseRealTime();
BENCHMARK_TEMPLATE(BM_PacketBatch, NewDelete)->Apply(packet_sizes)->UseRealTime();
BENCHMARK_TEMPLATE(BM_PacketBatch, MallocFree)->Apply(packet_sizes)->UseRealTime();

} // namespace
} // namespace nexus::benchmarks
