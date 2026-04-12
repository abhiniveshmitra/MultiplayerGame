#pragma once
// ============================================================================
// Sequence Lock (SeqLock)
// ============================================================================
// Read-heavy synchronization primitive used in the Linux kernel and HFT.
// - Writer increments a sequence counter (odd = writing, even = done)
// - Readers retry if they observe an odd sequence or if sequence changed
// - Writer NEVER blocks, readers never block the writer
// - Perfect for: one game loop writing state, many broadcast threads reading
// ============================================================================

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace maze::core {

/// SeqLock protecting a value of type T.
/// T should be trivially copyable for memcpy-based reads.
template<typename T>
class SeqLock {
    static_assert(std::is_trivially_copyable_v<T>,
                  "SeqLock<T> requires T to be trivially copyable");

public:
    SeqLock() : seq_(0), data_{} {}

    explicit SeqLock(const T& initial) : seq_(0), data_(initial) {}

    /// Write a new value. ONLY call from the single writer thread.
    void store(const T& value) noexcept {
        // Odd sequence = write in progress
        seq_.fetch_add(1, std::memory_order_release);

        // Use memcpy to avoid partial writes being visible as valid data.
        // The compiler will optimize this for small T.
        std::memcpy(&data_, &value, sizeof(T));

        // Even sequence = write complete
        seq_.fetch_add(1, std::memory_order_release);
    }

    /// Read the current value. May retry if a write is in progress.
    /// Safe to call from multiple reader threads concurrently.
    [[nodiscard]] T load() const noexcept {
        T result;
        std::uint32_t seq0, seq1;

        do {
            seq0 = seq_.load(std::memory_order_acquire);

            // Spin while writer is active (odd sequence number)
            while (seq0 & 1) {
                #if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
                    _mm_pause();  // x86 PAUSE instruction — reduces pipeline flush cost
                #elif defined(__aarch64__)
                    asm volatile("yield");
                #elif defined(_M_ARM64)
                    __yield();
                #endif
                seq0 = seq_.load(std::memory_order_acquire);
            }

            // Read the data
            std::memcpy(&result, &data_, sizeof(T));

            // Memory fence to ensure we see the data written before seq update
            std::atomic_thread_fence(std::memory_order_acquire);

            seq1 = seq_.load(std::memory_order_relaxed);

        } while (seq0 != seq1);  // Retry if sequence changed during read

        return result;
    }

    /// Get the current sequence number (for diagnostics).
    [[nodiscard]] std::uint32_t sequence() const noexcept {
        return seq_.load(std::memory_order_relaxed);
    }

private:
    alignas(64) std::atomic<std::uint32_t> seq_;
    alignas(64) T data_;
};

} // namespace maze::core
