#include <nexus/memory/fixed_buffer_pool.hpp>

#include <bit>
#include <cstdint>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace nexus::memory {
namespace {

constexpr auto borrowed = std::numeric_limits<std::size_t>::max();

std::size_t checked_stride(const FixedBufferPool::Config& config) {
    constexpr auto limit = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
    if (config.capacity == 0 || config.slot_size == 0) {
        throw std::invalid_argument("Pool capacity and slot size must be positive");
    }
    if (!std::has_single_bit(config.alignment) || config.alignment > limit) {
        throw std::invalid_argument("Pool alignment must be a power of two within PTRDIFF_MAX");
    }

    const auto mask = config.alignment - 1;
    if (config.slot_size > limit - mask) {
        throw std::length_error("Aligned slot size exceeds PTRDIFF_MAX");
    }
    const auto stride = (config.slot_size + mask) & ~mask;
    if (config.capacity > limit / stride || config.capacity > limit / sizeof(std::size_t)) {
        throw std::length_error("Pool storage or free list exceeds PTRDIFF_MAX");
    }
    return stride;
}

} // namespace

FixedBufferPool::FixedBufferPool(Config config, std::pmr::memory_resource& resource)
    : slot_size_(config.slot_size), stride_(checked_stride(config)),
      storage_(config.capacity * stride_, config.alignment, resource),
      next_(config.capacity, &resource), available_(config.capacity) {
    std::iota(next_.begin(), next_.end(), std::size_t{1});
}

std::byte* FixedBufferPool::try_borrow() noexcept {
    if (head_ == capacity()) {
        return nullptr;
    }
    const auto index = head_;
    head_ = next_[index];
    next_[index] = borrowed;
    --available_;
    return storage_.data() + index * stride_;
}

bool FixedBufferPool::release(std::byte* slot) noexcept {
    // Compare addresses first. Subtracting C++ pointers from unrelated blocks is undefined.
    const auto base = reinterpret_cast<std::uintptr_t>(storage_.data());
    const auto address = reinterpret_cast<std::uintptr_t>(slot);
    if (address < base || address - base >= storage_.size()) {
        return false;
    }
    const auto offset = address - base;
    if (offset % stride_ != 0) {
        return false;
    }
    const auto index = offset / stride_;
    if (next_[index] != borrowed) {
        return false;
    }
    next_[index] = head_;
    head_ = index;
    ++available_;
    return true;
}

} // namespace nexus::memory
