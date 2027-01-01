#include "worker_gate.hpp"

#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <semaphore>
#include <stop_token>
#include <thread>
#include <vector>

namespace {

using nexus::runtime::ThreadPool;
using nexus::runtime::test::Gate;
using nexus::runtime::test::wait_for_producers;
using Priority = ThreadPool::Priority;
using StopMode = ThreadPool::StopMode;
using Result = ThreadPool::SubmitResult;
using namespace std::chrono_literals;

TEST(Priority, BoundsUrgentBurstsAndKeepsBothQueuesInOrder) {
    EXPECT_THROW(ThreadPool({.worker_count = 1, .urgent_burst = 0}), std::invalid_argument);
    Gate gate;
    std::vector<int> order;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 8, .urgent_burst = 2});
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    for (int id = 1; id <= 3; ++id) {
        ASSERT_TRUE(pool.submit([&, id] { order.push_back(id); }));
    }
    for (int id = 10; id <= 14; ++id) {
        ASSERT_TRUE(pool.submit([&, id] { order.push_back(id); }, Priority::urgent));
    }
    EXPECT_EQ(pool.try_submit([] {}, Priority::urgent), Result::full);
    EXPECT_EQ(pool.queue_stats().peak_depth, 8U);
    gate.resume.release();
    pool.stop();
    EXPECT_EQ(order, (std::vector<int>{10, 11, 1, 12, 13, 2, 14, 3}));
}

TEST(Priority, DefaultBurstLetsRoutineWorkThroughWhileUrgentWorkRemains) {
    Gate gate;
    int completed = 0;
    ThreadPool pool(1);
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    auto routine = pool.submit_future([&] { return completed; });
    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(pool.submit([&] { ++completed; }, Priority::urgent));
    }
    gate.resume.release();
    pool.stop();
    EXPECT_EQ(routine.get(), 3);
    EXPECT_EQ(completed, 8);
}

TEST(Priority, CancellingAMiddleJobResolvesItsFutureAndWakesAProducer) {
    Gate gate;
    std::vector<int> order;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    ASSERT_TRUE(pool.submit([&] { order.push_back(1); }, Priority::urgent));
    auto removed = pool.submit_cancellable([&] { order.push_back(2); }, Priority::urgent);
    ASSERT_TRUE(pool.submit([&] { order.push_back(3); }, Priority::urgent));

    std::binary_semaphore accepted(0);
    std::jthread producer([&] {
        EXPECT_EQ(pool.wait_submit([&] { order.push_back(4); }, Priority::urgent),
                  Result::accepted);
        accepted.release();
    });
    EXPECT_TRUE(wait_for_producers(pool, 1));
    EXPECT_TRUE(pool.cancel(removed.ticket));
    ASSERT_EQ(removed.future.wait_for(0s), std::future_status::ready);
    EXPECT_THROW(removed.future.get(), ThreadPool::TaskCancelled);
    EXPECT_TRUE(accepted.try_acquire_for(5s));
    EXPECT_FALSE(pool.cancel(removed.ticket));
    EXPECT_EQ(pool.queue_stats().depth, 3U);
    gate.resume.release();
    pool.stop();
    EXPECT_EQ(order, (std::vector<int>{1, 3, 4}));
}

TEST(Priority, TicketsCannotCancelRunningForeignOrReusedSlots) {
    Gate first;
    Gate second;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 1});
    ThreadPool other({.worker_count = 1, .queue_capacity = 1});
    auto running = pool.submit_cancellable([&] { first.pause(); });
    ASSERT_TRUE(first.entered.try_acquire_for(5s));
    ASSERT_TRUE(other.submit([&] { second.pause(); }));
    ASSERT_TRUE(second.entered.try_acquire_for(5s));
    auto pending = pool.submit_cancellable([] { return 1; });
    auto foreign = other.submit_cancellable([] { return 2; });
    EXPECT_FALSE(pool.cancel({}));
    EXPECT_FALSE(pool.cancel(running.ticket));
    EXPECT_FALSE(other.cancel(pending.ticket));
    EXPECT_TRUE(pool.cancel(pending.ticket));
    auto replacement = pool.submit_cancellable([] { return 3; }, Priority::urgent);
    EXPECT_FALSE(pool.cancel(pending.ticket));
    first.resume.release();
    second.resume.release();
    pool.stop();
    other.stop();
    EXPECT_NO_THROW(running.future.get());
    EXPECT_THROW(pending.future.get(), ThreadPool::TaskCancelled);
    EXPECT_EQ(foreign.future.get(), 2);
    EXPECT_EQ(replacement.future.get(), 3);
}

TEST(Priority, DrainClosesAdmissionAndFinishesBothQueuesExactlyOnce) {
    Gate gate;
    std::array<int, 2> calls{};
    ThreadPool pool({.worker_count = 1, .queue_capacity = 2});
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    auto routine = pool.submit_cancellable([&](const std::stop_token& token) {
        ++calls[0];
        return token.stop_requested();
    });
    auto urgent = pool.submit_future([&] { ++calls[1]; }, Priority::urgent);
    std::jthread stopper([&] { pool.stop(StopMode::drain); });
    // A full queue cannot admit this producer before the gate opens.
    EXPECT_EQ(pool.wait_submit([] {}), Result::stopped);
    EXPECT_EQ(pool.try_submit([] {}, Priority::urgent), Result::stopped);
    EXPECT_FALSE(pool.cancel(routine.ticket));
    std::jthread later([&] { pool.stop(StopMode::cooperative); });
    gate.resume.release();
    stopper.join();
    later.join();
    EXPECT_FALSE(routine.future.get());
    EXPECT_NO_THROW(urgent.get());
    EXPECT_EQ(calls, (std::array<int, 2>{1, 1}));
}

TEST(Priority, CancelPendingLeavesTheRunningTaskAlone) {
    Gate gate;
    ThreadPool pool(1);
    auto running = pool.submit_future([&](const std::stop_token& token) {
        gate.pause();
        return token.stop_requested();
    });
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    auto pending = ThreadPool::make_task([] { return 1; });
    ASSERT_EQ(pool.try_submit(pending.job, Priority::urgent), Result::accepted);
    auto routine = pool.submit_future([] {});
    ASSERT_TRUE(pool.submit([] { FAIL() << "Cancelled job ran"; }));
    std::jthread stopper([&] { pool.stop(StopMode::cancel_pending); });
    ASSERT_EQ(pending.future.wait_for(5s), std::future_status::ready);
    EXPECT_THROW(pending.future.get(), ThreadPool::TaskCancelled);
    ASSERT_EQ(routine.wait_for(5s), std::future_status::ready);
    EXPECT_THROW(routine.get(), ThreadPool::TaskCancelled);
    EXPECT_EQ(pool.queue_stats().depth, 0U);
    EXPECT_EQ(pool.try_submit([] {}), Result::stopped);
    gate.resume.release();
    stopper.join();
    EXPECT_FALSE(running.get());
}

TEST(Priority, CooperativeStopSignalsBusyWorkersAndCancelsBothQueues) {
    std::counting_semaphore<4> entered(0);
    std::atomic<int> calls{0};
    ThreadPool pool({.worker_count = 4, .queue_capacity = 128});
    std::array<std::future<bool>, 4> active;
    for (auto& result : active) {
        result = pool.submit_future([&](const std::stop_token& token) {
            std::binary_semaphore stop(0);
            std::stop_callback wake(token, [&] {
                EXPECT_EQ(pool.queue_stats().depth, 0U);
                stop.release();
            });
            entered.release();
            return stop.try_acquire_for(10s) && token.stop_requested();
        });
    }
    for ([[maybe_unused]] const auto& result : active) {
        ASSERT_TRUE(entered.try_acquire_for(5s));
    }
    std::array<std::future<int>, 128> pending;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        pending[i] = pool.submit_future([&] { return ++calls; },
                                        i % 2 == 0 ? Priority::urgent : Priority::routine);
    }
    EXPECT_EQ(pool.queue_stats().depth, pending.size());
    pool.stop(StopMode::cooperative);
    for (auto& result : active) {
        EXPECT_TRUE(result.get());
    }
    for (auto& result : pending) {
        ASSERT_EQ(result.wait_for(0s), std::future_status::ready);
        EXPECT_THROW(result.get(), ThreadPool::TaskCancelled);
    }
    EXPECT_EQ(calls.load(), 0);
    EXPECT_EQ(pool.queue_stats().depth, 0U);
}

TEST(Priority, CooperativeStopReachesPlainAndPackagedJobs) {
    std::counting_semaphore<2> running(0);
    std::atomic<int> stopped{0};
    ThreadPool pool(2);
    const auto work = [&](const std::stop_token& token) {
        std::binary_semaphore signal(0);
        std::stop_callback wake(token, [&] { signal.release(); });
        running.release();
        if (signal.try_acquire_for(5s)) {
            ++stopped;
        }
    };
    ASSERT_TRUE(pool.submit(work));
    auto result = pool.submit_future(ThreadPool::Job{work});
    ASSERT_TRUE(running.try_acquire_for(5s));
    ASSERT_TRUE(running.try_acquire_for(5s));
    pool.stop(StopMode::cooperative);
    EXPECT_NO_THROW(result.get());
    EXPECT_EQ(stopped.load(), 2);
}

TEST(Priority, CancellationRacesDequeueWithExactlyOneOutcomePerJob) {
    std::array<std::atomic<int>, 128> calls{};
    std::array<Gate, 4> gates;
    ThreadPool pool(4);
    std::vector<ThreadPool::Submission<int>> tasks;
    for (auto& gate : gates) {
        ASSERT_TRUE(pool.submit([&gate] { gate.pause(); }));
        ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    }
    for (std::size_t i = 0; i < calls.size(); ++i) {
        tasks.push_back(pool.submit_cancellable([&, i] { return ++calls[i]; },
                                                i % 2 == 0 ? Priority::urgent : Priority::routine));
    }
    for (auto& gate : gates) {
        gate.resume.release();
    }
    std::array<bool, 128> cancelled{};
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        cancelled[i] = pool.cancel(tasks[i].ticket);
    }
    pool.stop();
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        auto& future = tasks[i].future;
        ASSERT_EQ(future.wait_for(0s), std::future_status::ready);
        if (cancelled[i]) {
            EXPECT_THROW(future.get(), ThreadPool::TaskCancelled);
        } else {
            EXPECT_EQ(future.get(), 1);
        }
        EXPECT_EQ(calls[i].load(), cancelled[i] ? 0 : 1);
    }
}

} // namespace
