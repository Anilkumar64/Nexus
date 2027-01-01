#pragma once

#include <nexus/memory/aligned_buffer.hpp>
#include <nexus/memory/allocation_stats.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>

namespace nexus::memory {

// Single-worker scratch storage. Destroy nontrivial objects before discarding
// their bytes. Rewind, reset and destruction never run object destructors.
class BumpAllocator {
    // Only these values rewind. Peak bytes and failures span every batch.
    struct LiveState {
        std::size_t cursor = 0;
        std::size_t bytes = 0;
        std::size_t blocks = 0;
    };

  public:
    // Tokens belong to one live allocator. Copies share the same single use.
    class Checkpoint {
        friend class BumpAllocator;
        const BumpAllocator* owner_ = nullptr;
        LiveState live_;
        std::uint64_t id_ = 0;
        std::uint64_t parent_ = 0;
    };

    // Capacity is in bytes, including padding. The resource must outlive the allocator.
    explicit BumpAllocator(std::size_t capacity,
                           std::pmr::memory_resource& resource = *std::pmr::new_delete_resource());

    BumpAllocator(const BumpAllocator&) = delete;
    BumpAllocator& operator=(const BumpAllocator&) = delete;
    BumpAllocator(BumpAllocator&&) = delete;
    BumpAllocator& operator=(BumpAllocator&&) = delete;

    // Zero bytes, invalid alignment or insufficient space return nullptr without advancing.
    [[nodiscard]] std::byte*
    try_allocate(std::size_t bytes, std::size_t alignment = alignof(std::max_align_t)) noexcept;

    // Save the cursor. Throws std::overflow_error if all checkpoint IDs have been used.
    [[nodiscard]] Checkpoint checkpoint();
    // Only the latest outstanding checkpoint can be consumed.
    [[nodiscard]] bool rewind(const Checkpoint& mark) noexcept;
    // Invalidate all allocations and checkpoints while keeping the backing block.
    void reset() noexcept;

    [[nodiscard]] AllocationStats snapshot() const noexcept;
    [[nodiscard]] std::size_t capacity() const noexcept {
        return storage_.size();
    }
    [[nodiscard]] std::size_t used() const noexcept {
        return live_.cursor;
    }
    [[nodiscard]] std::size_t remaining() const noexcept {
        return capacity() - live_.cursor;
    }

  private:
    AlignedBuffer storage_;
    LiveState live_;
    std::size_t peak_bytes_ = 0;
    std::uint64_t failed_requests_ = 0;
    std::uint64_t last_id_ = 0;
    std::uint64_t top_id_ = 0;
};

} // namespace nexus::memory
