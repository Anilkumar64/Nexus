#include <nexus/memory/aligned_buffer.hpp>
#include <nexus/memory/bump_allocator.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <memory_resource>
#include <new>

namespace {

using nexus::memory::BumpAllocator;

TEST(BumpAllocator, MixedAlignmentsConsumeExactlyTheCapacity) {
    BumpAllocator arena(64);
    auto* start = arena.try_allocate(3, 1);
    ASSERT_NE(start, nullptr);
    EXPECT_EQ(arena.used(), 3U);
    EXPECT_EQ(arena.try_allocate(5, 8), start + 8);
    EXPECT_EQ(arena.used(), 13U);
    EXPECT_EQ(arena.try_allocate(16, 16), start + 16);
    EXPECT_EQ(arena.try_allocate(32, 32), start + 32);
    EXPECT_EQ(arena.used(), arena.capacity());
    EXPECT_EQ(arena.remaining(), 0U);
    EXPECT_EQ(arena.try_allocate(1, 1), nullptr);
    EXPECT_EQ(arena.used(), 64U);
}

TEST(BumpAllocator, FailedRequestsConsumeNeitherBytesNorPadding) {
    BumpAllocator arena(64);
    auto* first = arena.try_allocate(3, 1);
    ASSERT_NE(first, nullptr);
    first[2] = std::byte{0x42};
    const auto mark = arena.checkpoint();

    EXPECT_EQ(arena.try_allocate(49, 16), nullptr); // 13 padding + 49 bytes exceeds 61.
    EXPECT_EQ(arena.try_allocate(0, 8), nullptr);
    EXPECT_EQ(arena.try_allocate(1, 0), nullptr);
    EXPECT_EQ(arena.try_allocate(1, 3), nullptr);
    EXPECT_EQ(arena.try_allocate(std::numeric_limits<std::size_t>::max(), 8), nullptr);
    EXPECT_EQ(arena.used(), 3U);
    EXPECT_EQ(arena.remaining(), 61U);
    EXPECT_EQ(arena.try_allocate(61, 1), first + 3);
    EXPECT_TRUE(arena.rewind(mark));
    EXPECT_EQ(arena.used(), 3U);
    EXPECT_EQ(first[2], std::byte{0x42});
}

TEST(BumpAllocator, SnapshotRestoresLiveCountsAndKeepsHistoryAcrossBatches) {
    BumpAllocator arena(64);
    const auto empty = arena.snapshot();
    EXPECT_EQ(empty.reserved_bytes, 64U);
    EXPECT_EQ(empty.current_bytes, 0U);
    EXPECT_EQ(empty.peak_bytes, 0U);
    EXPECT_EQ(empty.failed_requests, 0U);
    EXPECT_EQ(empty.outstanding_blocks, 0U);

    ASSERT_NE(arena.try_allocate(3, 1), nullptr);
    const auto outer = arena.checkpoint();
    ASSERT_NE(arena.try_allocate(5, 8), nullptr);
    const auto inner = arena.checkpoint();
    ASSERT_NE(arena.try_allocate(32, 32), nullptr);
    EXPECT_EQ(arena.try_allocate(1, 1), nullptr);
    EXPECT_FALSE(arena.rewind(outer));
    const auto full = arena.snapshot();
    EXPECT_EQ(arena.used(), 64U);
    EXPECT_EQ(full.current_bytes, 40U);
    EXPECT_EQ(full.peak_bytes, 40U);
    EXPECT_EQ(full.failed_requests, 1U);
    EXPECT_EQ(full.outstanding_blocks, 3U);

    ASSERT_TRUE(arena.rewind(inner));
    EXPECT_EQ(arena.try_allocate(49, 16), nullptr); // Only 48 fit after padding.
    EXPECT_EQ(arena.try_allocate(0, 1), nullptr);
    EXPECT_EQ(arena.try_allocate(1, 3), nullptr);
    const auto rewound = arena.snapshot();
    EXPECT_EQ(arena.used(), 13U);
    EXPECT_EQ(rewound.current_bytes, 8U);
    EXPECT_EQ(rewound.peak_bytes, 40U);
    EXPECT_EQ(rewound.failed_requests, 4U);
    EXPECT_EQ(rewound.outstanding_blocks, 2U);
    ASSERT_TRUE(arena.rewind(outer));
    EXPECT_EQ(arena.snapshot().current_bytes, 3U);
    EXPECT_EQ(arena.snapshot().outstanding_blocks, 1U);

    arena.reset();
    const auto reset = arena.snapshot();
    EXPECT_EQ(reset.reserved_bytes, 64U);
    EXPECT_EQ(reset.current_bytes, 0U);
    EXPECT_EQ(reset.peak_bytes, 40U);
    EXPECT_EQ(reset.failed_requests, 4U);
    EXPECT_EQ(reset.outstanding_blocks, 0U);
    ASSERT_NE(arena.try_allocate(1, 1), nullptr);
    EXPECT_EQ(arena.snapshot().peak_bytes, 40U);
    ASSERT_NE(arena.try_allocate(63, 1), nullptr);
    EXPECT_EQ(arena.snapshot().peak_bytes, 64U);
    EXPECT_EQ(arena.snapshot().outstanding_blocks, 2U);
}

TEST(BumpAllocator, AlignsTheActualAddressForOverAlignedRequests) {
    // Force a backing address 64 bytes past a 256-byte boundary.
    nexus::memory::AlignedBuffer bytes(320, 256);
    std::pmr::monotonic_buffer_resource resource(bytes.data() + 64, 256,
                                                 std::pmr::null_memory_resource());
    BumpAllocator arena(256, resource);
    EXPECT_EQ(arena.try_allocate(65, 256), nullptr);
    EXPECT_EQ(arena.used(), 0U);
    EXPECT_EQ(arena.try_allocate(64, 256), bytes.data() + 256);
    EXPECT_EQ(arena.remaining(), 0U);
}

TEST(BumpAllocator, NestedRewindPreservesEarlierBytesAndRecoversPadding) {
    BumpAllocator arena(64);
    auto* prefix = arena.try_allocate(3, 1);
    ASSERT_NE(prefix, nullptr);
    std::fill_n(prefix, 3, std::byte{0x11});
    const auto outer = arena.checkpoint();
    auto* middle = arena.try_allocate(5, 8);
    ASSERT_NE(middle, nullptr);
    std::fill_n(middle, 5, std::byte{0x22});
    const auto inner = arena.checkpoint();
    const auto copy = inner;
    auto* tail = arena.try_allocate(32, 32);
    ASSERT_NE(tail, nullptr);
    std::fill_n(tail, 32, std::byte{0x33});

    EXPECT_FALSE(arena.rewind(outer));
    EXPECT_EQ(arena.used(), 64U);
    ASSERT_TRUE(arena.rewind(inner));
    EXPECT_EQ(arena.used(), 13U);
    EXPECT_EQ(arena.try_allocate(32, 32), tail);
    EXPECT_FALSE(arena.rewind(copy));
    EXPECT_EQ(arena.used(), 64U);
    EXPECT_TRUE(std::all_of(middle, middle + 5, [](std::byte b) { return b == std::byte{0x22}; }));

    ASSERT_TRUE(arena.rewind(outer));
    EXPECT_EQ(arena.used(), 3U);
    EXPECT_EQ(arena.try_allocate(5, 8), middle);
    EXPECT_TRUE(std::all_of(prefix, prefix + 3, [](std::byte b) { return b == std::byte{0x11}; }));
}

TEST(BumpAllocator, RejectsForeignAndStaleMarksAtTheSameOffset) {
    BumpAllocator arena(32);
    BumpAllocator other(32);
    const auto first = arena.checkpoint();
    const auto foreign = other.checkpoint();
    EXPECT_FALSE(arena.rewind(foreign));
    const auto second = arena.checkpoint();
    EXPECT_FALSE(arena.rewind(first));
    ASSERT_TRUE(arena.rewind(second));
    ASSERT_TRUE(arena.rewind(first));

    const auto stale = arena.checkpoint();
    arena.reset();
    const auto current = arena.checkpoint();
    ASSERT_NE(arena.try_allocate(32), nullptr);
    EXPECT_FALSE(arena.rewind(stale));
    EXPECT_FALSE(arena.rewind(first));
    EXPECT_FALSE(arena.rewind({}));
    EXPECT_EQ(arena.remaining(), 0U);
    ASSERT_TRUE(arena.rewind(current));
    EXPECT_EQ(arena.remaining(), 32U);
}

TEST(BumpAllocator, ResetReusesOneBackingBlockAcrossBatches) {
    nexus::memory::AlignedBuffer bytes(128, 64);
    std::pmr::monotonic_buffer_resource resource(bytes.data(), bytes.size(),
                                                 std::pmr::null_memory_resource());
    BumpAllocator arena(bytes.size(), resource);
    for (int batch = 0; batch < 128; ++batch) {
        ASSERT_EQ(arena.try_allocate(1, 1), bytes.data());
        const auto mark = arena.checkpoint();
        ASSERT_EQ(arena.try_allocate(64, 64), bytes.data() + 64);
        ASSERT_EQ(arena.remaining(), 0U);
        arena.reset();
        EXPECT_EQ(arena.used(), 0U);
        EXPECT_EQ(arena.remaining(), bytes.size());
        EXPECT_FALSE(arena.rewind(mark));
    }
    EXPECT_EQ(arena.try_allocate(bytes.size(), 64), bytes.data());
}

TEST(BumpAllocator, EmptyArenaNeverAllocatesOrGrows) {
    auto& fail = *std::pmr::null_memory_resource();
    BumpAllocator arena(0, fail);
    EXPECT_EQ(arena.try_allocate(1), nullptr);
    arena.reset();
    EXPECT_EQ(arena.remaining(), 0U);
    EXPECT_THROW(BumpAllocator(1, fail), std::bad_alloc);
}

} // namespace
