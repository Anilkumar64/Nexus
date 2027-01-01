#pragma once

#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <semaphore>
#include <thread>

namespace nexus::runtime::test {

// A running job holds the only worker while the test controls queue occupancy.
struct Gate {
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};

    void pause() {
        entered.release();
        EXPECT_TRUE(resume.try_acquire_for(std::chrono::seconds(10)));
    }
};

inline bool wait_for_producers(const ThreadPool& pool, std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (pool.queue_stats().waiting_producers != count) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

} // namespace nexus::runtime::test
