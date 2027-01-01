#pragma once

#include "batch_cleanup.hpp"

#include <nexus/memory/bump_allocator.hpp>
#include <nexus/memory/fixed_buffer_pool.hpp>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>

namespace nexus::benchmarks {

inline constexpr std::size_t batch_size = 64;
inline constexpr std::size_t alignment = alignof(std::max_align_t);
inline constexpr std::array<std::size_t, 2> block_sizes{64, 1500};
using Blocks = std::array<std::byte*, batch_size>;
using LiveBlocks = std::span<std::byte* const>;

struct Pool {
    const std::size_t bytes;
    memory::FixedBufferPool storage{
        {.capacity = batch_size, .slot_size = bytes, .alignment = alignment}};

    std::byte* acquire() {
        return storage.try_borrow();
    }

    bool reclaim(LiveBlocks blocks) noexcept {
        bool success = true;
        for (auto* block : blocks) {
            success &= storage.release(block);
        }
        return success;
    }
};

struct Arena {
    const std::size_t bytes;
    // Reserve the same padded stride as the pool for each packet.
    memory::BumpAllocator storage{batch_size * ((bytes + alignment - 1) / alignment) * alignment};

    std::byte* acquire() {
        return storage.try_allocate(bytes, alignment);
    }

    bool reclaim(LiveBlocks) noexcept {
        storage.reset();
        return true;
    }
};

struct NewDelete {
    const std::size_t bytes;

    std::byte* acquire() const {
        return static_cast<std::byte*>(::operator new(bytes, std::nothrow));
    }

    bool reclaim(LiveBlocks blocks) const noexcept {
        for (auto* block : blocks) {
            ::operator delete(block);
        }
        return true;
    }
};

struct MallocFree {
    const std::size_t bytes;

    std::byte* acquire() const {
        return static_cast<std::byte*>(std::malloc(bytes));
    }

    bool reclaim(LiveBlocks blocks) const noexcept {
        for (auto* block : blocks) {
            std::free(block);
        }
        return true;
    }
};

// One lifetime and touch pattern for every allocator. The benchmark inserts a
// compiler barrier at the same point where correctness tests inspect the bytes.
template <class Allocator, class Inspect> bool run_batch(Allocator& allocator, Inspect inspect) {
    Blocks blocks;
    BatchCleanup cleanup([&](std::size_t count) noexcept {
        return allocator.reclaim(LiveBlocks{blocks}.first(count));
    });
    for (auto& block : blocks) {
        block = allocator.acquire();
        if (block == nullptr) {
            return false;
        }
        cleanup.acquired();
    }
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        std::memset(blocks[i], static_cast<int>(i + 1), allocator.bytes);
    }
    inspect(blocks);

    std::size_t checksum = 0;
    for (auto* block : blocks) {
        checksum += std::to_integer<unsigned>(block[0]);
        checksum += std::to_integer<unsigned>(block[allocator.bytes - 1]);
    }
    // Twice the sum of 1 through batch_size. Always reclaim, even on mismatch.
    return cleanup.finish() && checksum == batch_size * (batch_size + 1);
}

} // namespace nexus::benchmarks
