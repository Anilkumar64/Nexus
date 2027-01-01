#pragma once

#include <cstddef>
#include <cstdint>

namespace nexus::memory {

// Point-in-time copy taken on the owning worker. Byte peaks and failure
// counts cover the allocator's entire lifetime, including earlier batches.
struct AllocationStats {
    std::size_t reserved_bytes{}; // Backing block, including alignment padding.
    std::size_t current_bytes{};  // Live payloads, excluding padding.
    std::size_t peak_bytes{};
    std::uint64_t failed_requests{}; // Allocation attempts that returned nullptr.
    std::size_t outstanding_blocks{};
};

} // namespace nexus::memory
