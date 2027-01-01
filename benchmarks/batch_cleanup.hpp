#pragma once

#include <array>
#include <cstddef>
#include <memory_resource>
#include <utility>

namespace nexus::benchmarks {

// The callback releases the first N slots and must not throw. Only count a
// slot once allocation has succeeded and the caller has stored its pointer.
template <class Reclaim> class BatchCleanup {
  public:
    explicit BatchCleanup(Reclaim reclaim) : reclaim_(std::move(reclaim)) {}
    BatchCleanup(const BatchCleanup&) = delete;
    BatchCleanup& operator=(const BatchCleanup&) = delete;

    ~BatchCleanup() {
        if (count_ != 0) {
            reclaim_(count_);
        }
    }

    void acquired() noexcept {
        ++count_;
    }

    // A caller that needs the reclamation result can finish before scope exit.
    auto finish() noexcept {
        return reclaim_(std::exchange(count_, 0));
    }

  private:
    Reclaim reclaim_;
    std::size_t count_ = 0;
};

struct ResourceRequest {
    std::size_t bytes;
    std::size_t alignment;
};

// Repeat the same request pattern on deallocation, including a partial batch.
template <std::size_t Count, std::size_t PatternSize, class Inspect>
void run_resource_batch(std::pmr::memory_resource& resource, std::array<void*, Count>& slots,
                        const std::array<ResourceRequest, PatternSize>& requests, Inspect inspect) {
    static_assert(PatternSize > 0);
    BatchCleanup cleanup([&](std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            const auto request = requests[i % PatternSize];
            resource.deallocate(slots[i], request.bytes, request.alignment);
        }
    });
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto request = requests[i % PatternSize];
        slots[i] = resource.allocate(request.bytes, request.alignment);
        cleanup.acquired();
    }
    inspect(slots);
}

} // namespace nexus::benchmarks
