#pragma once
// ============================================================================
// Lock-Free Single-Producer Single-Consumer (SPSC) Ring Buffer
// ============================================================================
// Classic HFT optimizations:
// - Cache-line padded producer/consumer indices (no false sharing)
// - Cached shadow indices (tail_cache_ / head_cache_) to avoid cross-core
//   coherence traffic except when the ring actually appears full or empty
// - acquire/release memory ordering (never seq_cst)
// - Power-of-two capacity for branchless bitmask wraparound
// - Zero-copy try_pop(T& out) overload to avoid std::optional overhead
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <utility>

#include "core/cpu_hint.h"

namespace maze::core {

/// Lock-free SPSC ring buffer.
/// @tparam T  Element type
/// @tparam N  Buffer slots (power of two); usable capacity is N - 1.
template<typename T, std::size_t N>
class SPSCQueue {
    static_assert((N & (N - 1)) == 0, "SPSCQueue capacity must be a power of two");
    static_assert(N > 1, "SPSCQueue capacity must be > 1");

public:
    SPSCQueue() noexcept = default;

    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;

    /// Try to push an element by copy. Producer thread ONLY.
    bool try_push(const T& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & MASK;

        if (next == tail_cache_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (next == tail_cache_) {
                return false;  // Full
            }
        }

        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    /// Try to push an element by move. Producer thread ONLY.
    bool try_push(T&& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & MASK;

        if (next == tail_cache_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (next == tail_cache_) {
                return false;  // Full
            }
        }

        buffer_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    /// Construct in-place (reuses slot storage — no temp copy). Producer ONLY.
    template<typename... Args>
    bool try_emplace(Args&&... args) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & MASK;

        if (next == tail_cache_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (next == tail_cache_) {
                return false;
            }
        }

        buffer_[head] = T(std::forward<Args>(args)...);
        head_.store(next, std::memory_order_release);
        return true;
    }

    /// Pop into an existing object (zero-copy fast path). Consumer thread ONLY.
    bool try_pop(T& out) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);

        if (tail == head_cache_) {
            head_cache_ = head_.load(std::memory_order_acquire);
            if (tail == head_cache_) {
                return false;  // Empty
            }
        }

        out = std::move(buffer_[tail]);
        tail_.store((tail + 1) & MASK, std::memory_order_release);
        return true;
    }

    /// Pop returning std::optional<T>. Consumer thread ONLY.
    std::optional<T> try_pop() noexcept {
        T item;
        if (!try_pop(item)) {
            return std::nullopt;
        }
        return item;
    }

    /// Check if empty (approximate — safe from either thread).
    [[nodiscard]] bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

    /// Approximate element count (may be stale).
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const auto h = head_.load(std::memory_order_acquire);
        const auto t = tail_.load(std::memory_order_acquire);
        return (h - t) & MASK;
    }

    static constexpr std::size_t capacity() noexcept { return N - 1; }

private:
    static constexpr std::size_t MASK = N - 1;

    // Producer-owned cache line
    alignas(CACHE_LINE_SIZE) std::atomic<std::size_t> head_{0};
    std::size_t tail_cache_{0};

    // Consumer-owned cache line
    alignas(CACHE_LINE_SIZE) std::atomic<std::size_t> tail_{0};
    std::size_t head_cache_{0};

    // Ring storage on its own cache line
    alignas(CACHE_LINE_SIZE) std::array<T, N> buffer_{};
};

} // namespace maze::core
