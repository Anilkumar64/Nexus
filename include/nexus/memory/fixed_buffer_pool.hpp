#pragma once

#include <nexus/memory/aligned_buffer.hpp>
#include <nexus/memory/allocation_stats.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <vector>

namespace nexus::memory {

// One worker owns the pool and all its loans. Use it on that thread only.
// The resource must outlive the pool. Return all slots before destruction.
class FixedBufferPool {
  public:
    struct Config {
        std::size_t capacity{};
        std::size_t slot_size{};
        std::size_t alignment{};
    };

    explicit FixedBufferPool(
        Config config, std::pmr::memory_resource& resource = *std::pmr::new_delete_resource());
    // Report any unreturned slot indexes to stderr before releasing storage.
    ~FixedBufferPool();

    FixedBufferPool(const FixedBufferPool&) = delete;
    FixedBufferPool& operator=(const FixedBufferPool&) = delete;
    FixedBufferPool(FixedBufferPool&&) = delete;
    FixedBufferPool& operator=(FixedBufferPool&&) = delete;

    // Returns slot_size() writable bytes, or nullptr when every slot is in use.
    [[nodiscard]] std::byte* try_borrow() noexcept;

    // Returns false without changing the pool for a foreign, interior or free slot.
    [[nodiscard]] bool release(std::byte* slot) noexcept;

    [[nodiscard]] AllocationStats snapshot() const noexcept;
    [[nodiscard]] std::size_t capacity() const noexcept {
        return next_.size();
    }
    [[nodiscard]] std::size_t available() const noexcept {
        return available_;
    }
    [[nodiscard]] std::size_t slot_size() const noexcept {
        return slot_size_;
    }
    [[nodiscard]] std::size_t alignment() const noexcept {
        return storage_.alignment();
    }

  private:
    std::size_t slot_size_;
    std::size_t stride_;
    AlignedBuffer storage_;
    // Each free slot links to its successor. capacity() marks the end of the list.
    std::pmr::vector<std::size_t> next_;
    std::size_t head_ = 0;
    std::size_t available_;
    std::size_t peak_blocks_ = 0;
    std::uint64_t failed_requests_ = 0;
};

} // namespace nexus::memory
