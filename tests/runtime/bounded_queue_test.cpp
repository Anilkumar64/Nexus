#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <vector>

namespace {

using nexus::runtime::ThreadPool;
using Result = ThreadPool::SubmitResult;
using namespace std::chrono_literals;

// A running job holds the only worker while the test controls queue occupancy.
struct Gate {
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};

    void pause() {
        entered.release();
        EXPECT_TRUE(resume.try_acquire_for(10s));
    }
};

bool wait_for_producers(const ThreadPool& pool, std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (pool.queue_stats().waiting_producers != count) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

TEST(BoundedQueue, RejectsZeroCapacityAndDistinguishesEmptyFromStopped) {
    EXPECT_THROW(ThreadPool({.worker_count = 1, .queue_capacity = 0}), std::invalid_argument);
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    ThreadPool::Job empty;
    EXPECT_EQ(pool.try_submit(empty), Result::empty_job);
    pool.stop();
    ThreadPool::Job retained = [] {};
    EXPECT_EQ(pool.try_submit(retained), Result::stopped);
    EXPECT_FALSE(pool.submit(retained));
    EXPECT_TRUE(retained);
    EXPECT_EQ(pool.queue_stats().rejected, 3U);
}

TEST(BoundedQueue, FourthJobKeepsOwnershipAndResumesOnDequeue) {
    Gate initial;
    Gate first;
    std::vector<int> order;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    ASSERT_TRUE(pool.submit([&] { initial.pause(); }));
    ASSERT_TRUE(initial.entered.try_acquire_for(5s));
    EXPECT_EQ(pool.queue_stats().depth, 0U);

    ASSERT_TRUE(pool.submit([&] {
        first.pause();
        order.push_back(1);
    }));
    ASSERT_TRUE(pool.submit([&] { order.push_back(2); }));
    ASSERT_TRUE(pool.submit([&] { order.push_back(3); }));
    ThreadPool::Job fourth = [&, id = std::make_unique<int>(4)] { order.push_back(*id); };
    EXPECT_EQ(pool.try_submit(fourth), Result::full);
    EXPECT_TRUE(fourth);
    const auto full = pool.queue_stats();
    EXPECT_EQ(full.capacity, 3U);
    EXPECT_EQ(full.depth, 3U);
    EXPECT_EQ(full.rejected, 1U);

    std::binary_semaphore submitted(0);
    std::jthread producer([&] {
        EXPECT_EQ(pool.wait_submit(fourth), Result::accepted);
        submitted.release();
    });
    EXPECT_TRUE(wait_for_producers(pool, 1));
    initial.resume.release();
    EXPECT_TRUE(first.entered.try_acquire_for(5s));
    // Job 1 is still running. Its dequeue alone must let the producer finish.
    EXPECT_TRUE(submitted.try_acquire_for(5s));
    EXPECT_EQ(pool.queue_stats().depth, 3U);
    first.resume.release();
    pool.stop();
    producer.join();
    EXPECT_FALSE(fourth);
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3, 4}));
    const auto drained = pool.queue_stats();
    EXPECT_EQ(drained.depth, 0U);
    EXPECT_EQ(drained.peak_depth, 3U);
    EXPECT_EQ(drained.rejected, 1U);
}

TEST(BoundedQueue, StopWakesEveryProducerBeforeTheWorkerFinishes) {
    Gate gate;
    bool drained = false;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 1});
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    ASSERT_TRUE(pool.submit([&] { drained = true; }));

    std::counting_semaphore<2> finished(0);
    const auto produce = [&] {
        ThreadPool::Job job = [id = std::make_unique<int>(7)] { FAIL() << *id; };
        EXPECT_EQ(pool.wait_submit(job), Result::stopped);
        EXPECT_TRUE(job);
        finished.release();
    };
    std::jthread first(produce);
    std::jthread second(produce);
    EXPECT_TRUE(wait_for_producers(pool, 2));
    std::jthread stopper([&] { pool.stop(); });
    EXPECT_TRUE(finished.try_acquire_for(5s));
    EXPECT_TRUE(finished.try_acquire_for(5s));
    const auto closed = pool.queue_stats();
    EXPECT_EQ(closed.depth, 1U);
    EXPECT_EQ(closed.waiting_producers, 0U);
    EXPECT_EQ(closed.rejected, 2U);
    gate.resume.release();
    stopper.join();
    EXPECT_TRUE(drained);
}

TEST(BoundedQueue, RacingProducersCannotOverfillThreeSlots) {
    Gate gate;
    std::atomic<int> executed{0};
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    ASSERT_TRUE(pool.submit([&] { gate.pause(); }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    std::barrier start(4);
    std::array<std::jthread, 4> producers;
    for (auto& producer : producers) {
        producer = std::jthread([&] {
            start.arrive_and_wait();
            for (int i = 0; i < 64; ++i) {
                ThreadPool::Job job = [&] { ++executed; };
                const auto result = pool.try_submit(job);
                EXPECT_EQ(result, job ? Result::full : Result::accepted);
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    const auto stats = pool.queue_stats();
    EXPECT_EQ(stats.depth, 3U);
    EXPECT_EQ(stats.peak_depth, 3U);
    EXPECT_EQ(stats.rejected, 253U);
    gate.resume.release();
    pool.stop();
    EXPECT_EQ(executed.load(), 3);
}

TEST(BoundedQueue, WorkerCannotBlockOnItsOwnFullQueue) {
    Gate gate;
    std::binary_semaphore done(0);
    ThreadPool pool({.worker_count = 1, .queue_capacity = 1});
    ASSERT_TRUE(pool.submit([&] {
        gate.pause();
        ThreadPool::Job nested = [] {};
        EXPECT_EQ(pool.wait_submit(nested), Result::full);
        EXPECT_TRUE(nested);
        done.release();
    }));
    ASSERT_TRUE(gate.entered.try_acquire_for(5s));
    ASSERT_TRUE(pool.submit([] {}));
    gate.resume.release();
    EXPECT_TRUE(done.try_acquire_for(5s));
    pool.stop();
    EXPECT_EQ(pool.queue_stats().rejected, 1U);
}

} // namespace
