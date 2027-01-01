#include <nexus/version.hpp>

#include <benchmark/benchmark.h>

static void BM_Version(benchmark::State& state) {
    for (auto _ : state) {
        const char* result = nexus::version();
        benchmark::DoNotOptimize(result);
    }
}

BENCHMARK(BM_Version)->Unit(benchmark::kNanosecond);
