#pragma once
// ============================================================================
// Lock-Free Single-Producer Single-Consumer (SPSC) Ring Buffer
// ============================================================================
// Used in HFT systems for zero-contention message passing between threads.
// - Cache-line padded head/tail to prevent false sharing
// - acquire/release memory ordering (not seq_cst) for maximum throughput
// - Power-of-two size for branchless modulo via bitmask
// ============================================================================

#include <atomic>
#include <array>
#include <cstddef>
#include <cassert>
#include <optional>
#include <new>  // std::hardware_destructive_interference_size
#include <utility>

namespace maze::core {

// Cache line size — use standard constant if available, else 64
#ifdef __cpp_lib_hardware_interference_size
    inline constexpr std::size_t CACHE_LINE_SIZE = std::hardware_destructive_interference_size;
#else
    inline constexpr std::size_t CACHE_LINE_SIZE = 64;
#endif

/// Lock-free SPSC ring buffer.
/// @tparam T      Element type (must be trivially copyable for best performance)
/// @tparam N      Capacity (must be power of two)
template<typename T, std::size_t N>
class SPSCQueue {
    static_assert((N & (N - 1)) == 0, "SPSCQueue capacity must be a power of two");
    static_assert(N > 0, "SPSCQueue capacity must be > 0");

public:
    SPSCQueue() : head_(0), tail_(0) {}

    // Non-copyable, non-movable
    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;

    /// Try to push an element. Returns false if the queue is full.
    /// ONLY call from the producer thread.
    bool try_push(const T& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & MASK;

        if (next == tail_.load(std::memory_order_acquire)) {
            return false;  // Queue full
        }

        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    /// Try to push (move semantics).
    bool try_push(T&& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & MASK;

        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }

        buffer_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    /// Try to pop an element. Returns std::nullopt if queue is empty.
    /// ONLY call from the consumer thread.
    std::optional<T> try_pop() noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);

        if (tail == head_.load(std::memory_order_acquire)) {
            return std::nullopt;  // Queue empty
        }

        T item = std::move(buffer_[tail]);
        tail_.store((tail + 1) & MASK, std::memory_order_release);
        return item;
    }

    /// Check if empty (approximate — may be stale).
    [[nodiscard]] bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

    /// Approximate size (may be stale).
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const auto h = head_.load(std::memory_order_acquire);
        const auto t = tail_.load(std::memory_order_acquire);
        return (h - t) & MASK;
    }

    static constexpr std::size_t capacity() noexcept { return N - 1; }

private:
    static constexpr std::size_t MASK = N - 1;

    // Cache-line padded to prevent false sharing between producer and consumer
    alignas(CACHE_LINE_SIZE) std::atomic<std::size_t> head_;
    alignas(CACHE_LINE_SIZE) std::atomic<std::size_t> tail_;
    alignas(CACHE_LINE_SIZE) std::array<T, N> buffer_;
};

} // namespace maze::core
