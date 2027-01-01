#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <future>
#include <latch>
#include <memory>
#include <semaphore>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace {

using nexus::runtime::ThreadPool;
using namespace std::chrono_literals;

TEST(ThreadPool, RejectsZeroWorkersAndEmptyThreads) {
    EXPECT_THROW(ThreadPool(0), std::invalid_argument);
    EXPECT_THROW(ThreadPool(1, [](const ThreadPool::Worker&) { return std::jthread{}; }),
                 std::runtime_error);
}

TEST(ThreadPool, StartupFailureStopsAndJoinsEarlierWorkers) {
    std::latch started(2);
    std::atomic<int> stopped{0};
    int launches = 0;
    const auto launch = [&](ThreadPool::Worker run) {
        if (++launches == 3) {
            started.wait();
            throw std::system_error(
                std::make_error_code(std::errc::resource_unavailable_try_again));
        }
        return std::jthread([&, run = std::move(run)](const std::stop_token& token) {
            started.count_down();
            run(token);
            if (token.stop_requested()) {
                ++stopped;
            }
        });
    };

    EXPECT_THROW(ThreadPool(4, launch), std::system_error);
    EXPECT_EQ(launches, 3);
    EXPECT_EQ(stopped.load(), 2);
}

void check_numbered_jobs(std::size_t workers) {
    std::array<std::atomic<int>, 1024> calls{};
    ThreadPool pool(workers);
    EXPECT_FALSE(pool.submit({}));
    for (std::size_t id = 0; id < calls.size(); ++id) {
        ASSERT_TRUE(pool.submit([&, id] { ++calls[id]; }));
    }
    pool.stop();
    pool.stop();
    EXPECT_FALSE(pool.submit([&] { ++calls[0]; }));
    for (std::size_t id = 0; id < calls.size(); ++id) {
        EXPECT_EQ(calls[id].load(), 1) << "Job " << id;
    }
}

TEST(ThreadPool, OneWorkerRunsEveryNumberedJobOnce) {
    check_numbered_jobs(1);
}

TEST(ThreadPool, FourWorkersRunEveryNumberedJobOnce) {
    check_numbered_jobs(4);
}

TEST(ThreadPool, StopDrainsWorkQueuedBehindARunningJob) {
    std::binary_semaphore running(0);
    std::binary_semaphore stopping(0);
    bool saw_stop = false;
    int calls = 0;
    ThreadPool pool(1, [&](ThreadPool::Worker run) {
        return std::jthread([&, run = std::move(run)](const std::stop_token& token) {
            std::stop_callback wake(token, [&] { stopping.release(); });
            run(token);
        });
    });
    // The first job cannot finish until stop has closed the queue.
    ASSERT_TRUE(pool.submit([&] {
        running.release();
        saw_stop = stopping.try_acquire_for(5s);
    }));
    ASSERT_TRUE(running.try_acquire_for(5s));
    ASSERT_TRUE(pool.submit([&] { ++calls; }));
    pool.stop();
    EXPECT_TRUE(saw_stop);
    EXPECT_EQ(calls, 1);
}

TEST(ThreadPool, AllFourWorkersCanRunAtOnce) {
    std::array<std::thread::id, 4> ids{};
    std::counting_semaphore<4> entered(0);
    std::latch resume(1);
    ThreadPool pool(4);
    for (auto& id : ids) {
        EXPECT_TRUE(pool.submit([&] {
            id = std::this_thread::get_id();
            entered.release();
            resume.wait();
        }));
    }
    std::size_t running = 0;
    while (running < ids.size() && entered.try_acquire_for(5s)) {
        ++running;
    }
    resume.count_down();
    pool.stop();
    EXPECT_EQ(running, ids.size());
    EXPECT_EQ(std::set(ids.begin(), ids.end()).size(), ids.size());
}

TEST(ThreadPool, ReusesWorkerAndDrainsMoveOnlyJobsOnDestruction) {
    std::promise<std::thread::id> first;
    auto result = first.get_future();
    std::thread::id second;
    int value = 0;
    {
        ThreadPool pool(1);
        ASSERT_TRUE(pool.submit([&] { first.set_value(std::this_thread::get_id()); }));
        ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
        ASSERT_TRUE(pool.submit([&, data = std::make_unique<int>(42)] {
            second = std::this_thread::get_id();
            value = *data;
        }));
    }
    EXPECT_EQ(result.get(), second);
    EXPECT_NE(second, std::this_thread::get_id());
    EXPECT_EQ(value, 42);
}

TEST(ThreadPool, ThrowingJobAndSelfJoinCannotStrandLaterWork) {
    bool rejected = false;
    bool finished = false;
    ThreadPool pool(1);
    ASSERT_TRUE(pool.submit([&] {
        try {
            pool.stop();
        } catch (const std::logic_error&) {
            rejected = true;
        }
    }));
    ASSERT_TRUE(pool.submit([] { throw std::runtime_error("test error"); }));
    ASSERT_TRUE(pool.submit([&] { finished = true; }));
    pool.stop();
    EXPECT_TRUE(rejected);
    EXPECT_TRUE(finished);
}

TEST(ThreadPool, ConcurrentStopsDrainOnlyAcceptedJobs) {
    std::array<std::atomic<int>, 256> calls{};
    std::array<bool, 256> accepted{};
    ThreadPool pool(4);
    const auto submit = [&](std::size_t id) {
        accepted[id] = pool.submit([&, id] { ++calls[id]; });
    };
    submit(0);
    std::barrier start(3);
    std::jthread producer([&] {
        start.arrive_and_wait();
        for (std::size_t id = 1; id + 1 < calls.size(); ++id) {
            submit(id);
        }
    });
    std::jthread stopper([&] {
        start.arrive_and_wait();
        pool.stop();
    });
    start.arrive_and_wait();
    pool.stop();
    producer.join();
    stopper.join();
    submit(calls.size() - 1);
    EXPECT_TRUE(accepted.front());
    EXPECT_FALSE(accepted.back());
    for (std::size_t id = 0; id < calls.size(); ++id) {
        EXPECT_EQ(calls[id].load(), accepted[id] ? 1 : 0) << "Job " << id;
    }
}

} // namespace
