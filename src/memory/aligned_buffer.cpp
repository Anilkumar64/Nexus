#include <nexus/memory/aligned_buffer.hpp>

#include <bit>
#include <limits>
#include <stdexcept>
#include <utility>

namespace nexus::memory {

AlignedBuffer::AlignedBuffer(std::size_t bytes, std::size_t alignment,
                             std::pmr::memory_resource& resource) {
    constexpr auto limit = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
    if (!std::has_single_bit(alignment) || alignment > limit) {
        throw std::invalid_argument("Alignment must be a positive power of two within PTRDIFF_MAX");
    }
    // Leave room for alignment padding without ever adding it to an unchecked size.
    if (bytes > limit - (alignment - 1)) {
        throw std::length_error("Aligned buffer size exceeds PTRDIFF_MAX including padding");
    }
    if (bytes != 0) {
        auto* data = static_cast<std::byte*>(resource.allocate(bytes, alignment));
        block_ = {data, bytes, alignment, &resource};
    }
}

AlignedBuffer::~AlignedBuffer() {
    release();
}

AlignedBuffer::AlignedBuffer(AlignedBuffer&& other) noexcept
    : block_(std::exchange(other.block_, {})) {}

AlignedBuffer& AlignedBuffer::operator=(AlignedBuffer&& other) noexcept {
    if (this != &other) {
        release();
        block_ = std::exchange(other.block_, {});
    }
    return *this;
}

void AlignedBuffer::release() noexcept {
    if (!empty()) {
        block_.resource->deallocate(block_.data, block_.size, block_.alignment);
    }
}

} // namespace nexus::memory
