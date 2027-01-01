#pragma once

#include <cstddef>
#include <memory_resource>

namespace nexus::memory {

// Owns uninitialized bytes. A supplied resource must outlive the allocation,
// including any transfer of ownership to another buffer. Zero-size and
// moved-from buffers have null data, zero size and zero alignment.
class AlignedBuffer {
  public:
    AlignedBuffer() noexcept = default;
    // Alignment must be a positive power of two, even when bytes is zero.
    // Throws invalid_argument for alignment, length_error for size overflow
    // and bad_alloc if the resource cannot provide storage.
    AlignedBuffer(std::size_t bytes, std::size_t alignment,
                  std::pmr::memory_resource& resource = *std::pmr::new_delete_resource());
    ~AlignedBuffer();

    AlignedBuffer(const AlignedBuffer&) = delete;
    AlignedBuffer& operator=(const AlignedBuffer&) = delete;
    AlignedBuffer(AlignedBuffer&& other) noexcept;
    AlignedBuffer& operator=(AlignedBuffer&& other) noexcept;

    [[nodiscard]] std::byte* data() noexcept {
        return block_.data;
    }
    [[nodiscard]] const std::byte* data() const noexcept {
        return block_.data;
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return block_.size;
    }
    [[nodiscard]] std::size_t alignment() const noexcept {
        return block_.alignment;
    }
    [[nodiscard]] bool empty() const noexcept {
        return block_.data == nullptr;
    }

  private:
    // The resource needs the original size and alignment on deallocation.
    struct Block {
        std::byte* data;
        std::size_t size;
        std::size_t alignment;
        std::pmr::memory_resource* resource;
    };

    void release() noexcept;
    Block block_{};
};

} // namespace nexus::memory
