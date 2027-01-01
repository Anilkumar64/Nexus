#include <nexus/runtime/thread_pool.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <future>
#include <semaphore>
#include <utility>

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

void BM_WorkerFutures(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    nexus::runtime::ThreadPool pool(count);
    std::array<std::future<std::size_t>, 4> futures;
    std::array<std::size_t, 4> results{};
    for ([[maybe_unused]] auto _ : state) {
        for (std::size_t i = 0; i < count; ++i) {
            futures[i] = pool.submit_future([i] { return i + 1; });
        }
        // Give all jobs a chance to run concurrently before collecting any result.
        for (std::size_t i = 0; i < count; ++i) {
            results[i] = futures[i].get();
        }
        benchmark::DoNotOptimize(results);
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

void BM_FullQueue(benchmark::State& state) {
    using nexus::runtime::ThreadPool;
    std::binary_semaphore running(0);
    std::binary_semaphore resume(0);
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    if (!pool.submit([&] {
            running.release();
            resume.acquire();
        })) {
        state.SkipWithError("Could not pause the worker");
        return;
    }
    running.acquire();
    for (int i = 0; i < 3; ++i) {
        if (!pool.submit([] {})) {
            resume.release();
            state.SkipWithError("Could not fill three slots");
            return;
        }
    }

    ThreadPool::Job job = [] {};
    for ([[maybe_unused]] auto _ : state) {
        if (pool.try_submit(job) != ThreadPool::SubmitResult::full || !job) {
            state.SkipWithError("Full queue did not preserve the caller's job");
            break;
        }
    }
    resume.release();
}

// Time only the delay from releasing a busy worker until the controller job starts.
void BM_ControllerStart(benchmark::State& state) {
    using nexus::runtime::ThreadPool;
    using Clock = std::chrono::steady_clock;
    const bool urgent = state.range(0) == 1;
    const auto priority = urgent ? ThreadPool::Priority::urgent : ThreadPool::Priority::routine;
    constexpr int backlog = 32;
    std::binary_semaphore entered(0);
    std::binary_semaphore resume(0);
    int completed = 0;
    ThreadPool pool(1);
    for ([[maybe_unused]] auto _ : state) {
        completed = 0;
        if (!pool.submit([&] {
                entered.release();
                resume.acquire();
            })) {
            state.SkipWithError("Could not pause the worker");
            return;
        }
        entered.acquire();
        for (int i = 0; i < backlog; ++i) {
            if (!pool.submit([&] { ++completed; })) {
                resume.release();
                state.SkipWithError("Could not queue the routine backlog");
                return;
            }
        }
        auto controller =
            pool.submit_future([&] { return std::pair{Clock::now(), completed}; }, priority);
        auto finished = pool.submit_future([&] { return completed; });
        const auto start = Clock::now();
        resume.release();
        const auto [dispatched, earlier] = controller.get();
        if (finished.get() != backlog || earlier != (urgent ? 0 : backlog)) {
            state.SkipWithError("Unexpected controller order or incomplete routine work");
            return;
        }
        state.SetIterationTime(std::chrono::duration<double>(dispatched - start).count());
    }
}

BENCHMARK(BM_ReuseWorkers)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK(BM_WorkerFutures)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK(BM_FreshThreads)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK(BM_FullQueue)->UseRealTime();
BENCHMARK(BM_ControllerStart)->ArgName("urgent")->Arg(0)->Arg(1)->Iterations(5000)->UseManualTime();

} // namespace
