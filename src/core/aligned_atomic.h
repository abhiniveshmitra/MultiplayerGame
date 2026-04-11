#pragma once
// ============================================================================
// Cache-Line Aligned Atomic Wrapper
// ============================================================================
// Prevents false sharing — when two atomics on different cores happen to share
// the same cache line, causing constant invalidation (cache ping-pong).
// In HFT this is a well-known performance killer.
// ============================================================================

#include <atomic>
#include <cstddef>

namespace maze::core {

#ifdef __cpp_lib_hardware_interference_size
    inline constexpr std::size_t CACHELINE = std::hardware_destructive_interference_size;
#else
    inline constexpr std::size_t CACHELINE = 64;
#endif

/// Atomic value padded to its own cache line.
template<typename T>
struct alignas(CACHELINE) AlignedAtomic {
    std::atomic<T> value;

    AlignedAtomic() : value{} {}
    explicit AlignedAtomic(T v) : value(v) {}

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

    // Padding to ensure next object starts on a fresh cache line
    char padding_[CACHELINE - sizeof(std::atomic<T>)];
};

} // namespace maze::core
