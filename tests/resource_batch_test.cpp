#include "batch_cleanup.hpp"

#include <gtest/gtest.h>

#include <array>
#include <memory_resource>
#include <new>
#include <stdexcept>

namespace nexus::benchmarks {
namespace {

constexpr std::array<ResourceRequest, 4> scratch{{{3, 1}, {5, 8}, {16, 16}, {32, 32}}};
constexpr std::array<ResourceRequest, 1> packets{{{1500, 64}}};
using Slots = std::array<void*, 64>;

class TrackingResource final : public std::pmr::memory_resource {
  public:
    std::size_t limit = 64;
    std::size_t allocated = 0;
    std::size_t freed = 0;

  private:
    struct Allocation {
        void* address;
        std::size_t bytes;
        std::size_t alignment;
    };
    std::array<Allocation, 64> allocations_{};

    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (allocated == limit) {
            throw std::bad_alloc{};
        }
        auto* data = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        allocations_[allocated++] = {data, bytes, alignment};
        return data;
    }

    void do_deallocate(void* data, std::size_t bytes, std::size_t alignment) override {
        ASSERT_LT(freed, allocated);
        const auto& expected = allocations_[freed++];
        EXPECT_EQ(data, expected.address);
        EXPECT_EQ(bytes, expected.bytes);
        EXPECT_EQ(alignment, expected.alignment);
        std::pmr::new_delete_resource()->deallocate(expected.address, expected.bytes,
                                                    expected.alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};

void check_partial_batches(const auto& requests) {
    Slots slots{};
    for (std::size_t limit : {0U, 4U, 63U}) {
        SCOPED_TRACE(limit);
        TrackingResource resource;
        resource.limit = limit;
        const auto unexpected = [](const Slots&) { FAIL() << "Inspected a partial batch"; };
        EXPECT_THROW(run_resource_batch(resource, slots, requests, unexpected), std::bad_alloc);
        EXPECT_EQ(resource.allocated, limit);
        EXPECT_EQ(resource.freed, limit);
    }
}

TEST(ResourceBatch, ReleasesOnlySuccessfulScratchRequestsOnFailure) {
    check_partial_batches(scratch);
}

TEST(ResourceBatch, ReleasesOnlySuccessfulPacketRequestsOnFailure) {
    check_partial_batches(packets);
}

TEST(ResourceBatch, ReleasesAllBlocksAfterInspectionEvenWhenItThrows) {
    Slots slots{};
    for (bool fail : {false, true}) {
        TrackingResource resource;
        const auto inspect = [&](const Slots& live) {
            EXPECT_EQ(resource.allocated, live.size());
            EXPECT_EQ(resource.freed, 0U);
            if (fail) {
                throw std::runtime_error("inspection failed");
            }
        };
        if (fail) {
            EXPECT_THROW(run_resource_batch(resource, slots, scratch, inspect), std::runtime_error);
        } else {
            run_resource_batch(resource, slots, scratch, inspect);
        }
        EXPECT_EQ(resource.freed, slots.size());
    }
}

} // namespace
} // namespace nexus::benchmarks
