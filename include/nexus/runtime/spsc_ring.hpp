#pragma once

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace nexus::runtime {

// Exactly one thread pushes and one pops. Stop both before destroying the ring.
// Capacity is the usable count. One extra slot distinguishes full from empty.
template <class T, std::size_t Capacity> class SpscRing {
    static_assert(Capacity > 0 && Capacity < std::numeric_limits<std::size_t>::max());
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>);

  public:
    [[nodiscard]] static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

    // This describes the two indices only. T may do its own work when moved.
    [[nodiscard]] bool is_lock_free() const noexcept {
        return write_.is_lock_free() && read_.is_lock_free();
    }

    // A full ring leaves the caller's value untouched, including an rvalue.
    template <class U>
        requires std::constructible_from<T, U&&>
    [[nodiscard]] bool try_push(U&& value) noexcept(std::is_nothrow_constructible_v<T, U&&>) {
        const auto write = write_.load(std::memory_order_relaxed);
        const auto next = advance(write);
        // Acquire the consumer's release before reusing a slot.
        if (next == read_.load(std::memory_order_acquire)) {
            return false;
        }
        slots_[write].emplace(std::forward<U>(value));
        write_.store(next, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::optional<T> try_pop() noexcept {
        const auto read = read_.load(std::memory_order_relaxed);
        // Acquire the producer's release before reading the constructed value.
        if (read == write_.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        auto value = std::move(slots_[read]);
        slots_[read].reset();
        read_.store(advance(read), std::memory_order_release);
        return value;
    }

  private:
    static constexpr std::size_t advance(std::size_t index) noexcept {
        return index == Capacity ? 0 : index + 1;
    }

    // The storage separates the two writers without imposing cache-line alignment.
    std::atomic<std::size_t> write_{0};
    std::array<std::optional<T>, Capacity + 1> slots_{};
    std::atomic<std::size_t> read_{0};
};

} // namespace nexus::runtime
