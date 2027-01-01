#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

using nexus::runtime::ThreadPool;
using namespace std::chrono_literals;

TEST(TaskFuture, OnlyTheMiddleFutureRethrowsAndTheSameWorkerContinues) {
    std::array<std::thread::id, 3> ids{};
    ThreadPool pool(1);
    auto first = pool.submit_future([&] {
        ids[0] = std::this_thread::get_id();
        return 11;
    });
    auto failed = pool.submit_future([&]() -> int {
        ids[1] = std::this_thread::get_id();
        throw std::domain_error("invalid packet");
    });
    auto last = pool.submit_future([&] {
        ids[2] = std::this_thread::get_id();
        return 33;
    });

    ASSERT_EQ(first.wait_for(5s), std::future_status::ready);
    ASSERT_EQ(failed.wait_for(5s), std::future_status::ready);
    ASSERT_EQ(last.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(first.get(), 11);
    try {
        failed.get();
        FAIL() << "The task exception was lost";
    } catch (const std::domain_error& error) {
        EXPECT_STREQ(error.what(), "invalid packet");
    }
    EXPECT_EQ(last.get(), 33);
    EXPECT_EQ(ids[0], ids[1]);
    EXPECT_EQ(ids[1], ids[2]);
    EXPECT_NE(ids[0], std::this_thread::get_id());
    EXPECT_EQ(pool.queue_stats().rejected, 0U);
}

TEST(TaskFuture, MoveOnlyCaptureAndResultSurvivePoolDestruction) {
    auto input = std::make_unique<int>(42);
    const auto* original = input.get();
    std::future<std::unique_ptr<int>> result;
    {
        ThreadPool pool(1);
        result =
            pool.submit_future([value = std::move(input)]() mutable { return std::move(value); });
        EXPECT_EQ(input, nullptr);
    }
    ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
    auto value = result.get();
    ASSERT_NE(value, nullptr);
    EXPECT_EQ(value.get(), original);
    EXPECT_EQ(*value, 42);
    EXPECT_FALSE(result.valid());
}

TEST(TaskFuture, TimeoutLeavesVoidWorkPendingUntilItCompletes) {
    std::binary_semaphore resume(0);
    bool finished = false;
    ThreadPool pool(1);
    std::future<void> result = pool.submit_future([&] { finished = resume.try_acquire_for(5s); });
    EXPECT_EQ(result.wait_for(0s), std::future_status::timeout);
    resume.release();
    ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
    EXPECT_NO_THROW(result.get());
    EXPECT_TRUE(finished);

    auto failed = pool.submit_future([] { throw std::logic_error("void task"); });
    ASSERT_EQ(failed.wait_for(5s), std::future_status::ready);
    EXPECT_THROW(failed.get(), std::logic_error);
}

TEST(TaskFuture, FullQueueAllowsRetryWithTheOriginalFuture) {
    std::binary_semaphore entered(0);
    std::binary_semaphore resume(0);
    ThreadPool pool({.worker_count = 1, .queue_capacity = 1});
    ASSERT_TRUE(pool.submit([&] {
        entered.release();
        EXPECT_TRUE(resume.try_acquire_for(10s));
    }));
    ASSERT_TRUE(entered.try_acquire_for(5s));
    auto first = pool.submit_future([] { return 1; });
    try {
        (void)pool.submit_future([] { return 2; });
        FAIL() << "Submission unexpectedly returned a future";
    } catch (const std::system_error& error) {
        EXPECT_EQ(error.code(), std::errc::resource_unavailable_try_again);
    }

    auto task = ThreadPool::make_task([value = std::make_unique<int>(3)] { return *value; });
    EXPECT_EQ(pool.try_submit(task.job), ThreadPool::SubmitResult::full);
    EXPECT_TRUE(task.job);
    EXPECT_EQ(task.future.wait_for(0s), std::future_status::timeout);
    resume.release();
    ASSERT_EQ(pool.wait_submit(task.job), ThreadPool::SubmitResult::accepted);
    EXPECT_FALSE(task.job);
    ASSERT_EQ(first.wait_for(5s), std::future_status::ready);
    ASSERT_EQ(task.future.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(first.get(), 1);
    EXPECT_EQ(task.future.get(), 3);
    EXPECT_EQ(pool.queue_stats().rejected, 2U);
}

TEST(TaskFuture, StoppedPoolRejectsImmediately) {
    ThreadPool pool(1);
    pool.stop();
    try {
        (void)pool.submit_future([] {});
        FAIL() << "Stopped pool unexpectedly returned a future";
    } catch (const std::system_error& error) {
        EXPECT_EQ(error.code(), std::errc::operation_canceled);
    }
    EXPECT_EQ(pool.queue_stats().rejected, 1U);
}

TEST(TaskFuture, EmptyCallablesCannotReachTheWorker) {
    ThreadPool pool(1);
    int (*null_function)() = nullptr;
    EXPECT_THROW((void)pool.submit_future(null_function), std::invalid_argument);
    EXPECT_THROW((void)pool.submit_future(ThreadPool::Job{}), std::invalid_argument);
    auto next = pool.submit_future([] { return 7; });
    ASSERT_EQ(next.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(next.get(), 7);
}

} // namespace
