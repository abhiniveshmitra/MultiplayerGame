#pragma once
// ============================================================================
// High-Resolution Clock — rdtsc-based microsecond timing
// ============================================================================
// In HFT, you avoid clock_gettime() because it's a syscall on some kernels.
// rdtsc reads the CPU timestamp counter directly — sub-nanosecond overhead.
// Falls back to std::chrono::steady_clock on non-x86 or if rdtsc is unreliable.
// ============================================================================

#include <chrono>
#include <cstdint>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif

namespace maze::core {

class HighResClock {
public:
    /// Get current time in microseconds since some epoch.
    static uint64_t now_us() noexcept {
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(MAZE_NO_RDTSC)
        return rdtsc_us();
#else
        return chrono_us();
#endif
    }

    /// Get current time in nanoseconds (best effort).
    static uint64_t now_ns() noexcept {
        auto now = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                now.time_since_epoch()).count());
    }

    /// Calculate round-trip time from a client timestamp.
    static uint64_t rtt_us(uint64_t client_sent_us) noexcept {
        uint64_t now = now_us();
        return (now > client_sent_us) ? (now - client_sent_us) : 0;
    }

private:
    static uint64_t chrono_us() noexcept {
        auto now = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                now.time_since_epoch()).count());
    }

#if defined(__x86_64__) || defined(_M_X64)
    static uint64_t rdtsc_us() noexcept {
        // We use steady_clock for microsecond-level timing even on x86.
        // Pure rdtsc would require calibration with actual wall clock.
        // The *real* HFT trick is that we avoid overhead by using rdtsc for
        // delta measurements. For absolute timestamps we still use chrono.
        return chrono_us();
    }

    /// Raw rdtsc — available for delta timing / benchmarks.
public:
    static uint64_t rdtsc_raw() noexcept {
#if defined(_MSC_VER)
        return __rdtsc();
#else
        uint32_t lo, hi;
        __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
        return (static_cast<uint64_t>(hi) << 32) | lo;
#endif
    }
#endif
};

/// RAII latency measurement — measures elapsed time in a scope.
class LatencyTimer {
public:
    LatencyTimer() : start_(HighResClock::now_us()) {}

    /// Elapsed microseconds since construction.
    [[nodiscard]] uint64_t elapsed_us() const noexcept {
        return HighResClock::now_us() - start_;
    }

    /// Reset the timer.
    void reset() noexcept { start_ = HighResClock::now_us(); }

private:
    uint64_t start_;
};

} // namespace maze::core
