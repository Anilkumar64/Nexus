#include "packet_batch.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <stdexcept>

namespace nexus::benchmarks {
namespace {

template <class Allocator> void check_batches(std::size_t bytes) {
    SCOPED_TRACE(bytes);
    Allocator allocator{bytes};
    std::size_t inspections = 0;
    const auto inspect = [&](const Blocks& blocks) {
        ++inspections;
        ASSERT_EQ(blocks.size(), 64U);
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            SCOPED_TRACE(i);
            const auto* block = blocks[i];
            ASSERT_NE(block, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(block) % alignof(std::max_align_t), 0U);
            // A distinct fill value per block also exposes overlapping live payloads.
            const auto expected = static_cast<std::byte>(i + 1);
            ASSERT_TRUE(std::all_of(block, block + bytes,
                                    [expected](std::byte value) { return value == expected; }));
        }
        if constexpr (requires { allocator.storage.snapshot(); }) {
            const auto stats = allocator.storage.snapshot();
            EXPECT_EQ(stats.outstanding_blocks, 64U);
            EXPECT_EQ(stats.current_bytes, 64 * bytes);
        }
    };

    for (std::size_t batch = 1; batch <= 3; ++batch) {
        ASSERT_TRUE(run_batch(allocator, inspect));
        EXPECT_EQ(inspections, batch);
        if constexpr (requires { allocator.storage.snapshot(); }) {
            const auto stats = allocator.storage.snapshot();
            EXPECT_EQ(stats.outstanding_blocks, 0U);
            EXPECT_EQ(stats.current_bytes, 0U);
            EXPECT_EQ(stats.failed_requests, 0U);
        }
    }
}

template <class Allocator> class PacketBatchTest : public ::testing::Test {};
using Allocators = ::testing::Types<Pool, Arena, NewDelete, MallocFree>;
TYPED_TEST_SUITE(PacketBatchTest, Allocators);

TYPED_TEST(PacketBatchTest, HoldsAndTouchesTheSamePayloads) {
    ASSERT_EQ(block_sizes, (std::array<std::size_t, 2>{64, 1500}));
    for (const auto bytes : block_sizes) {
        check_batches<TypeParam>(bytes);
    }
}

TYPED_TEST(PacketBatchTest, ThrowingInspectorReclaimsTheBatchAndAllowsReuse) {
    // Count releases even for the heap paths that have no allocation snapshot.
    struct Tracked : TypeParam {
        std::size_t returned = 0;
        bool reclaim(LiveBlocks blocks) noexcept {
            returned += blocks.size();
            return TypeParam::reclaim(blocks);
        }
    };
    Tracked allocator{{1500}};
    const auto fail = [](const Blocks&) { throw std::runtime_error("inspection failed"); };
    EXPECT_THROW(run_batch(allocator, fail), std::runtime_error);
    EXPECT_EQ(allocator.returned, batch_size);
    if constexpr (requires { allocator.storage.snapshot(); }) {
        EXPECT_EQ(allocator.storage.snapshot().outstanding_blocks, 0U);
        EXPECT_EQ(allocator.storage.snapshot().current_bytes, 0U);
    }
    EXPECT_TRUE(run_batch(allocator, [](const Blocks&) {}));
    EXPECT_EQ(allocator.returned, 2 * batch_size);
}

TEST(PacketBatch, FailedReclamationIsReportedWithoutRetryingIt) {
    struct FailingReturn : NewDelete {
        std::size_t calls = 0;
        bool reclaim(LiveBlocks blocks) noexcept {
            ++calls;
            NewDelete::reclaim(blocks);
            return false;
        }
    };
    FailingReturn allocator{{64}};
    EXPECT_FALSE(run_batch(allocator, [](const Blocks&) {}));
    EXPECT_EQ(allocator.calls, 1U);
}

TEST(PacketBatch, ExhaustionReturnsThePartialBatchWithoutTouchingIt) {
    Pool pool{64};
    auto* held = pool.acquire();
    ASSERT_NE(held, nullptr);
    EXPECT_FALSE(run_batch(pool, [](const Blocks&) { FAIL() << "Inspected a partial batch"; }));
    EXPECT_EQ(pool.storage.snapshot().outstanding_blocks, 1U);
    EXPECT_TRUE(pool.storage.release(held));
    EXPECT_TRUE(run_batch(pool, [](const Blocks&) {}));
}

TEST(PacketBatch, BadChecksumFailsAfterReclaimingAllBlocks) {
    Arena arena{1500};
    EXPECT_FALSE(run_batch(arena, [](const Blocks& blocks) { blocks.back()[1499] = std::byte{}; }));
    EXPECT_EQ(arena.storage.used(), 0U);
    EXPECT_EQ(arena.storage.snapshot().outstanding_blocks, 0U);
}

} // namespace
} // namespace nexus::benchmarks
