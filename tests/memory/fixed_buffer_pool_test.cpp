#include <nexus/memory/fixed_buffer_pool.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <stdexcept>

namespace {

using nexus::memory::FixedBufferPool;

class CountingResource final : public std::pmr::memory_resource {
  public:
    std::size_t allocations = 0;
    std::size_t releases = 0;
    std::size_t allocation_limit = 2;

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (allocations == allocation_limit) {
            throw std::bad_alloc();
        }
        ++allocations;
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* data, std::size_t bytes, std::size_t alignment) override {
        ++releases;
        std::pmr::new_delete_resource()->deallocate(data, bytes, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};

TEST(FixedBufferPool, Exhausts64SlotsAndReusesTheReturnedAddressWithoutAllocating) {
    CountingResource resource;
    {
        FixedBufferPool pool({.capacity = 64, .slot_size = 1500, .alignment = 64}, resource);
        ASSERT_EQ(resource.allocations, 2U);
        ASSERT_EQ(pool.capacity(), 64U);
        ASSERT_EQ(pool.slot_size(), 1500U);
        ASSERT_EQ(pool.alignment(), 64U);

        std::array<std::byte*, 64> slots{};
        for (std::size_t round = 0; round < 128; ++round) {
            SCOPED_TRACE(round);
            for (std::size_t i = 0; i < slots.size(); ++i) {
                auto* slot = pool.try_borrow();
                ASSERT_NE(slot, nullptr);
                ASSERT_EQ(reinterpret_cast<std::uintptr_t>(slot) % pool.alignment(), 0U);
                ASSERT_EQ(std::find(slots.begin(), slots.begin() + i, slot), slots.begin() + i);
                slots[i] = slot;
                std::fill_n(slot, pool.slot_size(), static_cast<std::byte>(i));
            }
            EXPECT_EQ(pool.available(), 0U);
            EXPECT_EQ(pool.try_borrow(), nullptr);

            auto* returned = slots[round % slots.size()];
            ASSERT_TRUE(pool.release(returned));
            EXPECT_EQ(pool.available(), 1U);
            ASSERT_EQ(pool.try_borrow(), returned);
            EXPECT_EQ(pool.try_borrow(), nullptr);

            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (slots[i] != returned) {
                    EXPECT_EQ(slots[i][0], static_cast<std::byte>(i));
                    EXPECT_EQ(slots[i][pool.slot_size() - 1], static_cast<std::byte>(i));
                }
                ASSERT_TRUE(pool.release(slots[i]));
            }
            ASSERT_EQ(pool.available(), pool.capacity());
        }
        EXPECT_EQ(resource.allocations, 2U);
        EXPECT_EQ(resource.releases, 0U);
    }
    EXPECT_EQ(resource.releases, 2U);
}

TEST(FixedBufferPool, SnapshotSeparatesReservedStorageFromLiveLoans) {
    CountingResource resource;
    FixedBufferPool pool({.capacity = 2, .slot_size = 1500, .alignment = 64}, resource);
    const auto empty = pool.snapshot();
    EXPECT_EQ(empty.reserved_bytes, 3072U);
    EXPECT_EQ(empty.current_bytes, 0U);
    EXPECT_EQ(empty.peak_bytes, 0U);
    EXPECT_EQ(empty.failed_requests, 0U);
    EXPECT_EQ(empty.outstanding_blocks, 0U);

    auto* first = pool.try_borrow();
    auto* second = pool.try_borrow();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(pool.try_borrow(), nullptr);
    EXPECT_EQ(pool.try_borrow(), nullptr);
    const auto full = pool.snapshot();
    EXPECT_EQ(full.current_bytes, 3000U);
    EXPECT_EQ(full.peak_bytes, 3000U);
    EXPECT_EQ(full.outstanding_blocks, 2U);
    EXPECT_EQ(full.failed_requests, 2U);

    ASSERT_TRUE(pool.release(first));
    EXPECT_FALSE(pool.release(first));
    const auto held = pool.snapshot();
    EXPECT_EQ(held.reserved_bytes, 3072U);
    EXPECT_EQ(held.current_bytes, 1500U);
    EXPECT_EQ(held.peak_bytes, 3000U);
    EXPECT_EQ(held.failed_requests, 2U);
    EXPECT_EQ(held.outstanding_blocks, 1U);

    ASSERT_TRUE(pool.release(second));
    const auto returned = pool.snapshot();
    EXPECT_EQ(returned.reserved_bytes, 3072U);
    EXPECT_EQ(returned.current_bytes, 0U);
    EXPECT_EQ(returned.peak_bytes, 3000U);
    EXPECT_EQ(returned.failed_requests, 2U);
    EXPECT_EQ(returned.outstanding_blocks, 0U);
    EXPECT_EQ(held.outstanding_blocks, 1U);
    EXPECT_EQ(resource.allocations, 2U);
}

// Exercise the real destructor in a child so GoogleTest can check stderr.
void run_pool_until_shutdown(bool return_all) {
    FixedBufferPool pool({.capacity = 3, .slot_size = 65, .alignment = 64});
    auto* first = pool.try_borrow();
    auto* second = pool.try_borrow();
    auto* third = pool.try_borrow();
    if (!pool.release(second) || (return_all && (!pool.release(first) || !pool.release(third)))) {
        std::_Exit(EXIT_FAILURE);
    }
}

TEST(FixedBufferPool, ShutdownReportsOnlyUnreturnedSlotIndexes) {
    EXPECT_EXIT(
        {
            run_pool_until_shutdown(false);
            std::_Exit(EXIT_SUCCESS);
        },
        ::testing::ExitedWithCode(EXIT_SUCCESS),
        "FixedBufferPool shutdown outstanding_blocks=2 current_bytes=130 unreturned_slots=0,2\n$");
}

TEST(FixedBufferPool, ShutdownWithAllSlotsReturnedIsSilent) {
    EXPECT_EXIT(
        {
            run_pool_until_shutdown(true);
            std::_Exit(EXIT_SUCCESS);
        },
        ::testing::ExitedWithCode(EXIT_SUCCESS), "^$");
}

TEST(FixedBufferPool, InvalidReturnsLeaveBothFreeListsIntact) {
    FixedBufferPool pool({.capacity = 2, .slot_size = 65, .alignment = 64});
    FixedBufferPool other({.capacity = 1, .slot_size = 65, .alignment = 64});
    auto* first = pool.try_borrow();
    auto* second = pool.try_borrow();
    auto* foreign = other.try_borrow();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_NE(foreign, nullptr);

    EXPECT_FALSE(pool.release(nullptr));
    EXPECT_FALSE(pool.release(foreign));
    EXPECT_FALSE(pool.release(first + 1));
    EXPECT_FALSE(pool.release(first + 64)); // Aligned, but inside the payload.
    EXPECT_FALSE(pool.release(first + 65)); // Padding.
    EXPECT_EQ(pool.available(), 0U);
    EXPECT_EQ(pool.try_borrow(), nullptr);
    EXPECT_EQ(other.available(), 0U);

    ASSERT_TRUE(pool.release(first));
    EXPECT_FALSE(pool.release(first));
    EXPECT_EQ(pool.available(), 1U);
    EXPECT_EQ(pool.try_borrow(), first);
    EXPECT_EQ(pool.try_borrow(), nullptr);
    EXPECT_TRUE(pool.release(first));
    EXPECT_TRUE(pool.release(second));
    EXPECT_TRUE(other.release(foreign));
    EXPECT_EQ(pool.available(), 2U);
    EXPECT_EQ(other.available(), 1U);
}

TEST(FixedBufferPool, PreservesAlignmentEvenForOneByteSlots) {
    for (std::size_t alignment : {1U, 16U, 32U, 64U}) {
        FixedBufferPool pool({.capacity = 2, .slot_size = 1, .alignment = alignment});
        auto* first = pool.try_borrow();
        auto* second = pool.try_borrow();
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        ASSERT_NE(first, second);
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(first) % alignment, 0U);
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(second) % alignment, 0U);
        *first = std::byte{1};
        *second = std::byte{2};
        EXPECT_EQ(*first, std::byte{1});
        EXPECT_TRUE(pool.release(first));
        EXPECT_TRUE(pool.release(second));
    }
}

TEST(FixedBufferPool, RejectsInvalidDimensionsAndOverflowBeforeAllocation) {
    auto& fail = *std::pmr::null_memory_resource();
    constexpr auto limit = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
    EXPECT_THROW(FixedBufferPool({0, 64, 64}, fail), std::invalid_argument);
    EXPECT_THROW(FixedBufferPool({1, 0, 64}, fail), std::invalid_argument);
    EXPECT_THROW(FixedBufferPool({1, 64, 0}, fail), std::invalid_argument);
    EXPECT_THROW(FixedBufferPool({1, 64, 3}, fail), std::invalid_argument);
    EXPECT_THROW(FixedBufferPool({1, limit, 64}, fail), std::length_error);
    EXPECT_THROW(FixedBufferPool({limit / 128 + 1, 65, 64}, fail), std::length_error);
    EXPECT_THROW(FixedBufferPool({limit, 1, 1}, fail), std::length_error);
    EXPECT_THROW(FixedBufferPool({1, 64, 64}, fail), std::bad_alloc);
}

TEST(FixedBufferPool, FreesStorageIfFreeListAllocationFails) {
    CountingResource resource;
    resource.allocation_limit = 1;
    EXPECT_THROW(FixedBufferPool({64, 1500, 64}, resource), std::bad_alloc);
    EXPECT_EQ(resource.allocations, 1U);
    EXPECT_EQ(resource.releases, 1U);
}

} // namespace
