#pragma once
// ============================================================================
// High-Resolution Calibrated Clock — Invariant TSC with fixed-point scaling
// ============================================================================
// Calibrates CPU timestamp counter (RDTSCP on x86_64, CNTVCT_EL0 on ARM64)
// once against std::chrono::steady_clock, then converts cycles to nanoseconds
// with a single integer multiply-shift (no syscall, no float on hot path).
// Automatically falls back to steady_clock if calibration looks unstable.
// ============================================================================

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86) || defined(_M_ARM64))
#include <intrin.h>
#endif

namespace maze::core {

class HighResClock {
public:
    struct Calibration {
        uint64_t base_tsc = 0;
        uint64_t base_ns = 0;
        uint64_t mult_q32 = 0;   // (ns / cycle) * 2^32
        uint64_t freq_hz = 0;
        bool use_tsc = false;
    };

    /// Explicitly trigger calibration at startup so hot paths never pay it.
    static const Calibration& calibrate(int sample_ms = 8) noexcept {
        static const Calibration cal = run_calibration(sample_ms);
        return cal;
    }

    /// True if using hardware timestamp counter instead of steady_clock.
    static bool using_tsc() noexcept {
        return calibrate().use_tsc;
    }

    /// Estimated TSC / counter frequency in Hz (0 if falling back to chrono).
    static uint64_t tsc_freq_hz() noexcept {
        return calibrate().freq_hz;
    }

    /// Raw monotonic CPU timestamp counter.
    static uint64_t rdtsc_raw() noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
        unsigned int aux = 0;
        return __rdtscp(&aux);
#elif defined(__x86_64__)
        uint32_t lo = 0, hi = 0;
        __asm__ volatile("rdtscp" : "=a"(lo), "=d"(hi) : : "rcx");
        return (static_cast<uint64_t>(hi) << 32) | lo;
#elif defined(__aarch64__)
        uint64_t cnt = 0;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(cnt));
        return cnt;
#else
        return chrono_ns();
#endif
    }

    /// Monotonic time in nanoseconds.
    static uint64_t now_ns() noexcept {
        const auto& cal = calibrate();
        if (cal.use_tsc) {
            const uint64_t raw = rdtsc_raw();
            const uint64_t delta = (raw >= cal.base_tsc) ? (raw - cal.base_tsc) : 0;
            return cal.base_ns + mul_shift32(delta, cal.mult_q32);
        }
        return chrono_ns();
    }

    /// Monotonic time in microseconds.
    static uint64_t now_us() noexcept {
        return now_ns() / 1000ULL;
    }

    /// Round-trip time in microseconds from an earlier local timestamp.
    static uint64_t rtt_us(uint64_t client_sent_us) noexcept {
        const uint64_t now = now_us();
        return (now > client_sent_us) ? (now - client_sent_us) : 0;
    }

private:
    static uint64_t chrono_ns() noexcept {
        const auto now = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                now.time_since_epoch()).count());
    }

    static uint64_t mul_shift32(uint64_t a, uint64_t b) noexcept {
        // Pure ISO C++20 exact (a * b) >> 32 mod 2^64 (no __int128 / intrinsics).
        const uint64_t a_lo = a & 0xFFFFFFFFULL;
        const uint64_t a_hi = a >> 32;
        const uint64_t b_lo = b & 0xFFFFFFFFULL;
        const uint64_t b_hi = b >> 32;
        return ((a_lo * b_lo) >> 32) + (a_lo * b_hi) + (a_hi * b_lo) + ((a_hi * b_hi) << 32);
    }

    static Calibration run_calibration(int sample_ms) noexcept {
        Calibration cal;
#if (defined(_MSC_VER) && defined(_M_X64)) || defined(__x86_64__) || defined(__aarch64__)
        // Take a baseline pair and sleep briefly to measure frequency accurately.
        const uint64_t t0_ns = chrono_ns();
        const uint64_t t0_tsc = rdtsc_raw();

        if (sample_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sample_ms));
        }

        const uint64_t t1_tsc = rdtsc_raw();
        const uint64_t t1_ns = chrono_ns();

        if (t1_tsc > t0_tsc && t1_ns > t0_ns) {
            const uint64_t d_tsc = t1_tsc - t0_tsc;
            const uint64_t d_ns = t1_ns - t0_ns;
            const double freq = static_cast<double>(d_tsc) * 1'000'000'000.0 /
                                static_cast<double>(d_ns);

            // Accept ARM generic timers (>= 1 MHz) and x86 TSCs (100 MHz..12 GHz).
#if defined(__aarch64__)
            constexpr double MIN_FREQ = 1.0e6;
#else
            constexpr double MIN_FREQ = 1.0e8;
#endif
            constexpr double MAX_FREQ = 1.2e10;

            if (freq >= MIN_FREQ && freq <= MAX_FREQ) {
                const double ns_per_cycle_q32 =
                    (static_cast<double>(d_ns) * 4294967296.0) / static_cast<double>(d_tsc);
                // Ensure multiplier fits comfortably in uint64_t (true for freq >= 1 Hz).
                cal.base_tsc = t1_tsc;
                cal.base_ns = t1_ns;
                cal.mult_q32 = static_cast<uint64_t>(ns_per_cycle_q32 + 0.5);
                cal.freq_hz = static_cast<uint64_t>(freq + 0.5);
                cal.use_tsc = (cal.mult_q32 > 0);
            }
        }
#else
        (void)sample_ms;
#endif
        return cal;
    }
};

/// RAII latency measurement — measures elapsed time in a scope.
class LatencyTimer {
public:
    LatencyTimer() noexcept : start_ns_(HighResClock::now_ns()) {}

    [[nodiscard]] uint64_t elapsed_ns() const noexcept {
        const uint64_t now = HighResClock::now_ns();
        return (now > start_ns_) ? (now - start_ns_) : 0;
    }

    [[nodiscard]] uint64_t elapsed_us() const noexcept {
        return elapsed_ns() / 1000ULL;
    }

    void reset() noexcept { start_ns_ = HighResClock::now_ns(); }

private:
    uint64_t start_ns_;
};

} // namespace maze::core
