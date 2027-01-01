#include <nexus/memory/aligned_buffer.hpp>

#include <benchmark/benchmark.h>

namespace {

constexpr std::size_t alignment = 64;

void BM_AlignedBuffer(benchmark::State& state) {
    const auto bytes = static_cast<std::size_t>(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        nexus::memory::AlignedBuffer buffer(bytes, alignment);
        auto* data = buffer.data();
        benchmark::DoNotOptimize(data);
    }
}

void BM_DirectResource(benchmark::State& state) {
    const auto bytes = static_cast<std::size_t>(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto* resource = std::pmr::new_delete_resource();
        void* data = resource->allocate(bytes, alignment);
        benchmark::DoNotOptimize(data);
        resource->deallocate(data, bytes, alignment);
    }
}

BENCHMARK(BM_AlignedBuffer)->Arg(65)->Arg(4096);
BENCHMARK(BM_DirectResource)->Arg(65)->Arg(4096);

} // namespace
