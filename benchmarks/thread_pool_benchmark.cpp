#include <nexus/runtime/thread_pool.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <semaphore>

namespace {

// Use the same tiny numbered jobs and completion signal in both measurements.
struct Batch {
    std::array<std::size_t, 4> results{};
    std::counting_semaphore<4> completed{0};

    auto job(std::size_t id) {
        return [this, id] {
            results[id] = id + 1;
            completed.release();
        };
    }

    void wait(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            completed.acquire();
        }
        benchmark::DoNotOptimize(results);
    }
};

void BM_ReuseWorkers(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    Batch batch;
    nexus::runtime::ThreadPool pool(count);
    for ([[maybe_unused]] auto _ : state) {
        for (std::size_t i = 0; i < count; ++i) {
            if (!pool.submit(batch.job(i))) {
                state.SkipWithError("Worker pool rejected a job");
                return;
            }
        }
        batch.wait(count);
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

void BM_FreshThreads(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    Batch batch;
    std::array<std::jthread, 4> threads;
    for ([[maybe_unused]] auto _ : state) {
        for (std::size_t i = 0; i < count; ++i) {
            threads[i] = std::jthread(batch.job(i));
        }
        batch.wait(count);
        for (std::size_t i = 0; i < count; ++i) {
            threads[i].join();
        }
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

BENCHMARK(BM_ReuseWorkers)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK(BM_FreshThreads)->Arg(1)->Arg(4)->UseRealTime();

} // namespace
