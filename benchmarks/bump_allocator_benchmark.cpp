#include "batch_cleanup.hpp"

#include <nexus/memory/bump_allocator.hpp>

#include <benchmark/benchmark.h>

#include <array>

namespace {

constexpr std::array<nexus::benchmarks::ResourceRequest, 4> requests{
    {{3, 1}, {5, 8}, {16, 16}, {32, 32}}};
constexpr std::size_t batch_size = 64;

void BM_BumpBatch(benchmark::State& state) {
    nexus::memory::BumpAllocator arena(1024);
    std::array<std::byte*, batch_size> slots{};
    for ([[maybe_unused]] auto _ : state) {
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto request = requests[i % requests.size()];
            slots[i] = arena.try_allocate(request.bytes, request.alignment);
            if (slots[i] == nullptr) {
                state.SkipWithError("Batch exceeded the scratch arena");
                return;
            }
        }
        benchmark::DoNotOptimize(slots);
        arena.reset();
    }
}

void BM_DirectScratchBatch(benchmark::State& state) {
    auto* resource = std::pmr::new_delete_resource();
    std::array<void*, batch_size> slots{};
    for ([[maybe_unused]] auto _ : state) {
        nexus::benchmarks::run_resource_batch(*resource, slots, requests,
                                              [](auto& live) { benchmark::DoNotOptimize(live); });
    }
}

BENCHMARK(BM_BumpBatch);
BENCHMARK(BM_DirectScratchBatch);

} // namespace
