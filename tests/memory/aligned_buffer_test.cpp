#include <nexus/memory/aligned_buffer.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace {

using nexus::memory::AlignedBuffer;

static_assert(!std::is_copy_constructible_v<AlignedBuffer>);
static_assert(!std::is_copy_assignable_v<AlignedBuffer>);
static_assert(std::is_nothrow_move_constructible_v<AlignedBuffer>);
static_assert(std::is_nothrow_move_assignable_v<AlignedBuffer>);

// Each instance observes one allocation, including which resource frees it.
class TrackingResource final : public std::pmr::memory_resource {
  public:
    int allocations = 0;
    int releases = 0;

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        pointer_ = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        size_ = bytes;
        alignment_ = alignment;
        ++allocations;
        return pointer_;
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override {
        EXPECT_EQ(pointer, pointer_);
        EXPECT_EQ(bytes, size_);
        EXPECT_EQ(alignment, alignment_);
        ++releases;
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }

    void* pointer_{};
    std::size_t size_{};
    std::size_t alignment_{};
};

void expect_empty(const AlignedBuffer& buffer) {
    EXPECT_TRUE(buffer.empty());
    // AlignedBuffer explicitly guarantees these queries after a move.
    // NOLINTBEGIN(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(buffer.data(), nullptr);
    EXPECT_EQ(buffer.size(), 0U);
    EXPECT_EQ(buffer.alignment(), 0U);
    // NOLINTEND(clang-analyzer-cplusplus.Move)
}

TEST(AlignedBuffer, AlignsOddAndExactSizes) {
    for (std::size_t alignment : {1U, 16U, 32U, 64U}) {
        for (std::size_t size : {1U, 17U, 63U, 64U, 65U, 4097U}) {
            SCOPED_TRACE(::testing::Message() << "size=" << size << " alignment=" << alignment);
            AlignedBuffer buffer(size, alignment);
            ASSERT_NE(buffer.data(), nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(buffer.data()) % alignment, 0U);
            EXPECT_EQ(buffer.size(), size);
            EXPECT_EQ(buffer.alignment(), alignment);
            std::fill_n(buffer.data(), size, std::byte{0x5a});
            EXPECT_EQ(std::as_const(buffer).data()[size - 1], std::byte{0x5a});
        }
    }
}

TEST(AlignedBuffer, SupportsAnOverAlignedObject) {
    struct alignas(64) Record {
        int value;
    };
    AlignedBuffer buffer(sizeof(Record), alignof(Record));
    auto* record = std::construct_at(reinterpret_cast<Record*>(buffer.data()), 42);
    EXPECT_EQ(record->value, 42);
    std::destroy_at(record);
}

TEST(AlignedBuffer, ZeroSizeSkipsAllocation) {
    expect_empty(AlignedBuffer{});
    expect_empty(AlignedBuffer(0, 64, *std::pmr::null_memory_resource()));
}

TEST(AlignedBuffer, RejectsInvalidAlignmentEvenForZeroSize) {
    TrackingResource resource;
    for (std::size_t alignment : {0U, 3U, 24U}) {
        EXPECT_THROW(AlignedBuffer(17, alignment, resource), std::invalid_argument);
        EXPECT_THROW(AlignedBuffer(0, alignment, resource), std::invalid_argument);
    }
    constexpr auto highest_bit = std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);
    EXPECT_THROW(AlignedBuffer(1, highest_bit, resource), std::invalid_argument);
    EXPECT_EQ(resource.allocations, 0);
}

TEST(AlignedBuffer, RejectsOverflowBeforeAllocation) {
    auto& fail = *std::pmr::null_memory_resource();
    constexpr auto limit = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
    EXPECT_THROW(AlignedBuffer(std::numeric_limits<std::size_t>::max(), 64, fail),
                 std::length_error);
    EXPECT_THROW(AlignedBuffer(limit, 64, fail), std::length_error);
    EXPECT_THROW(AlignedBuffer(limit - 63, 64, fail), std::bad_alloc);
}

TEST(AlignedBuffer, FailedAllocationLeavesExistingOwnerIntact) {
    AlignedBuffer owner(17, 16);
    auto* original = owner.data();
    owner.data()[16] = std::byte{0x42};
    EXPECT_THROW(owner = AlignedBuffer(65, 64, *std::pmr::null_memory_resource()), std::bad_alloc);
    EXPECT_EQ(owner.data(), original);
    EXPECT_EQ(owner.size(), 17U);
    EXPECT_EQ(owner.data()[16], std::byte{0x42});
}

TEST(AlignedBuffer, MovesOwnershipAndReleasesEachBlockExactlyOnce) {
    TrackingResource source_resource;
    TrackingResource destination_resource;
    {
        AlignedBuffer source(65, 64, source_resource);
        auto* original = source.data();
        original[64] = std::byte{0x42};
        AlignedBuffer middle(std::move(source));
        expect_empty(source); // NOLINT(bugprone-use-after-move)
        EXPECT_EQ(middle.data(), original);

        AlignedBuffer destination(17, 16, destination_resource);
        destination = std::move(middle);
        expect_empty(middle); // NOLINT(bugprone-use-after-move)
        EXPECT_EQ(destination_resource.releases, 1);
        EXPECT_EQ(source_resource.releases, 0);
        EXPECT_EQ(destination.data(), original);
        EXPECT_EQ(destination.size(), 65U);
        EXPECT_EQ(destination.alignment(), 64U);
        EXPECT_EQ(destination.data()[64], std::byte{0x42});
    }
    EXPECT_EQ(source_resource.allocations, 1);
    EXPECT_EQ(source_resource.releases, 1);
    EXPECT_EQ(destination_resource.allocations, 1);
    EXPECT_EQ(destination_resource.releases, 1);
}

TEST(AlignedBuffer, SelfMovePreservesOwnershipAndEmptyMoveReleasesIt) {
    TrackingResource resource;
    AlignedBuffer buffer(7, 32, resource);
    auto* original = buffer.data();
    auto& alias = buffer;
    buffer = std::move(alias);
    EXPECT_EQ(buffer.data(), original);
    EXPECT_EQ(resource.releases, 0);
    buffer = AlignedBuffer{};
    expect_empty(buffer);
    EXPECT_EQ(resource.releases, 1);
}

} // namespace
