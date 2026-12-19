#pragma once
// ============================================================================
// Cache-Line Aligned Atomic Wrapper
// ============================================================================
// Prevents false sharing — when two atomics on different cores share the same
// cache line, causing constant invalidation (cache ping-pong).
// ============================================================================

#include <atomic>
#include <cstddef>

#include "core/cpu_hint.h"

namespace maze::core {

inline constexpr std::size_t CACHELINE = CACHE_LINE_SIZE;

/// Atomic value padded to its own cache line.
template<typename T>
struct alignas(CACHELINE) AlignedAtomic {
    static_assert(sizeof(std::atomic<T>) <= CACHELINE,
                  "atomic<T> exceeds cache line size");

    std::atomic<T> value;

    AlignedAtomic() noexcept : value{} {}
    explicit AlignedAtomic(T v) noexcept : value(v) {}

    T load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
        return value.load(order);
    }

    void store(T v, std::memory_order order = std::memory_order_seq_cst) noexcept {
        value.store(v, order);
    }

    T exchange(T v, std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value.exchange(v, order);
    }

    bool compare_exchange_strong(T& expected, T desired,
                                  std::memory_order success = std::memory_order_seq_cst,
                                  std::memory_order fail = std::memory_order_seq_cst) noexcept {
        return value.compare_exchange_strong(expected, desired, success, fail);
    }
};

} // namespace maze::core
