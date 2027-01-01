#include <nexus/memory/bump_allocator.hpp>

#include <bit>
#include <limits>
#include <memory>
#include <stdexcept>

namespace nexus::memory {

BumpAllocator::BumpAllocator(std::size_t capacity, std::pmr::memory_resource& resource)
    : storage_(capacity, 64, resource) {}

std::byte* BumpAllocator::try_allocate(std::size_t bytes, std::size_t alignment) noexcept {
    auto space = remaining();
    if (bytes == 0 || bytes > space || !std::has_single_bit(alignment)) {
        return nullptr;
    }

    // Align a local candidate so a failed request cannot consume padding.
    void* candidate = storage_.data() + cursor_;
    if (std::align(alignment, bytes, candidate, space) == nullptr) {
        return nullptr;
    }
    // std::align subtracts only the padding. The requested bytes still count as space.
    cursor_ = capacity() - (space - bytes);
    return static_cast<std::byte*>(candidate);
}

BumpAllocator::Checkpoint BumpAllocator::checkpoint() {
    if (last_id_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Checkpoint identifiers exhausted");
    }

    Checkpoint mark;
    mark.owner_ = this;
    mark.cursor_ = cursor_;
    mark.parent_ = top_id_;
    mark.id_ = ++last_id_;
    top_id_ = mark.id_;
    return mark;
}

bool BumpAllocator::rewind(const Checkpoint& mark) noexcept {
    if (mark.owner_ != this || mark.id_ != top_id_) {
        return false;
    }
    cursor_ = mark.cursor_;
    top_id_ = mark.parent_;
    return true;
}

void BumpAllocator::reset() noexcept {
    cursor_ = 0;
    top_id_ = 0;
    // Keep last_id_ so an old token never becomes valid in a new batch.
}

} // namespace nexus::memory
