#include <nexus/runtime/spsc_ring.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

using nexus::runtime::SpscRing;
using namespace std::chrono_literals;

TEST(SpscRing, OneSlotDistinguishesEmptyFromEveryPayload) {
    SpscRing<std::uint64_t, 1> ring;
    EXPECT_EQ(ring.capacity(), 1U);
    for (const auto value : {std::uint64_t{0}, std::numeric_limits<std::uint64_t>::max()}) {
        EXPECT_FALSE(ring.try_pop());
        ASSERT_TRUE(ring.try_push(value));
        EXPECT_FALSE(ring.try_push(42));
        EXPECT_EQ(ring.try_pop(), value);
        EXPECT_FALSE(ring.try_pop());
    }
}

TEST(SpscRing, WrapsRepeatedlyWhileFullAndPartiallyOccupied) {
    SpscRing<int, 3> ring;
    ASSERT_TRUE(ring.try_push(0));
    ASSERT_TRUE(ring.try_push(1));
    for (int i = 0; i < 1000; ++i) {
        ASSERT_TRUE(ring.try_push(i + 2));
        ASSERT_FALSE(ring.try_push(-1));
        ASSERT_EQ(ring.try_pop(), i);
    }
    EXPECT_EQ(ring.try_pop(), 1000);
    EXPECT_EQ(ring.try_pop(), 1001);
    EXPECT_FALSE(ring.try_pop());
}

TEST(SpscRing, FullRingPreservesTheCallersMoveOnlyValue) {
    SpscRing<std::unique_ptr<int>, 1> ring;
    ASSERT_TRUE(ring.try_push(std::make_unique<int>(1)));
    auto next = std::make_unique<int>(2);
    EXPECT_FALSE(ring.try_push(std::move(next)));
    ASSERT_TRUE(next);
    auto first = ring.try_pop().value_or(nullptr);
    ASSERT_TRUE(first);
    EXPECT_EQ(*first, 1);
    ASSERT_TRUE(ring.try_push(std::move(next)));
    EXPECT_FALSE(next);
    auto second = ring.try_pop().value_or(nullptr);
    ASSERT_TRUE(second);
    EXPECT_EQ(*second, 2);
}

TEST(SpscRing, DestructionReleasesPendingValues) {
    std::weak_ptr<int> pending;
    {
        SpscRing<std::shared_ptr<int>, 1> ring;
        auto value = std::make_shared<int>(42);
        pending = value;
        ASSERT_TRUE(ring.try_push(std::move(value)));
        EXPECT_FALSE(pending.expired());
    }
    EXPECT_TRUE(pending.expired());
}

TEST(SpscRing, ConstructionFailureDoesNotPublishAnItem) {
    struct Value {
        explicit Value(int input) : number(input) {
            if (input < 0) {
                throw std::invalid_argument("negative sequence");
            }
        }
        int number;
    };
    SpscRing<Value, 1> ring;
    EXPECT_THROW((void)ring.try_push(-1), std::invalid_argument);
    EXPECT_FALSE(ring.try_pop());
    ASSERT_TRUE(ring.try_push(7));
    if (const auto result = ring.try_pop()) {
        EXPECT_EQ(result->number, 7);
    } else {
        FAIL() << "The ring did not recover after failed construction";
    }
}

TEST(SpscRing, TransfersOneMillionSequenceNumbersInOrder) {
    constexpr std::uint64_t count = 1'000'000;
    SpscRing<std::uint64_t, 1024> ring;
    RecordProperty("indices_lock_free", ring.is_lock_free() ? "true" : "false");
    if constexpr (std::atomic<std::size_t>::is_always_lock_free) {
        EXPECT_TRUE(ring.is_lock_free());
    }

    std::jthread producer([&](const std::stop_token& stop) {
        for (std::uint64_t sequence = 0; sequence < count; ++sequence) {
            while (!ring.try_push(sequence)) {
                if (stop.stop_requested()) {
                    return;
                }
                std::this_thread::yield();
            }
        }
    });
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    for (std::uint64_t expected = 0; expected < count;) {
        if (auto item = ring.try_pop()) {
            ASSERT_EQ(*item, expected);
            ++expected;
        } else {
            ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "Waiting for " << expected;
            std::this_thread::yield();
        }
    }
    producer.join();
    EXPECT_FALSE(ring.try_pop());
}

} // namespace
