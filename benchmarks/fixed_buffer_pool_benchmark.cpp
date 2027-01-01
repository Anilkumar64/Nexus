#include <nexus/memory/fixed_buffer_pool.hpp>

#include <benchmark/benchmark.h>

#include <array>

namespace {

constexpr std::size_t capacity = 64;
constexpr std::size_t packet_size = 1500;
constexpr std::size_t alignment = 64;

void BM_PoolBurst(benchmark::State& state) {
    nexus::memory::FixedBufferPool pool(
        {.capacity = capacity, .slot_size = packet_size, .alignment = alignment});
    std::array<std::byte*, capacity> slots{};
    for ([[maybe_unused]] auto _ : state) {
        for (auto& slot : slots) {
            slot = pool.try_borrow();
        }
        benchmark::DoNotOptimize(slots);
        for (auto* slot : slots) {
            if (!pool.release(slot)) {
                state.SkipWithError("Pool failed to supply or accept a slot");
                return;
            }
        }
    }
}

void BM_DirectResourceBurst(benchmark::State& state) {
    auto* resource = std::pmr::new_delete_resource();
    std::array<void*, capacity> slots{};
    for ([[maybe_unused]] auto _ : state) {
        for (auto& slot : slots) {
            slot = resource->allocate(packet_size, alignment);
        }
        benchmark::DoNotOptimize(slots);
        for (auto* slot : slots) {
            resource->deallocate(slot, packet_size, alignment);
        }
    }
}

BENCHMARK(BM_PoolBurst);
BENCHMARK(BM_DirectResourceBurst);

} // namespace
