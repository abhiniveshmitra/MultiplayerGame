#pragma once
// ============================================================================
// Fixed-Size HDR Log-Linear Histogram — Zero-Alloc, Zero-Eviction Telemetry
// ============================================================================
// Records samples in O(1) across 32 power-of-two groups x 16 linear sub-buckets
// (512 uint64_t counters = 4 KB, fits inside L1 cache).
// Unlike a ring buffer, outliers are NEVER evicted, so p99.9 and max remain
// exact across matches of any duration.
//   - Range: 0 .. 34,359,738,367 (e.g., ~34 seconds in nanoseconds)
//   - Worst-case bucket precision: <= 6.25% above value 32 (exact below 32)
// ============================================================================

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace maze::core {

struct HDRSummary {
    uint64_t count = 0;
    uint64_t last = 0;
    uint64_t min = 0;
    uint64_t max = 0;
    double mean = 0.0;
    uint64_t p50 = 0;
    uint64_t p95 = 0;
    uint64_t p99 = 0;
    uint64_t p999 = 0;
};

class HDRHistogram {
    static constexpr std::size_t SUB_BITS = 4;
    static constexpr std::size_t SUB_BUCKETS = std::size_t{1} << SUB_BITS;  // 16
    static constexpr std::size_t NUM_GROUPS = 32;
    static constexpr std::size_t TOTAL_BUCKETS = NUM_GROUPS * SUB_BUCKETS;  // 512

public:
    void record(uint64_t value) noexcept {
        ++buckets_[bucket_index(value)];
        ++count_;
        last_ = value;
        sum_ += static_cast<double>(value);
        if (value < min_) min_ = value;
        if (value > max_) max_ = value;
    }

    void reset() noexcept {
        buckets_.fill(0);
        count_ = 0;
        last_ = 0;
        sum_ = 0.0;
        min_ = std::numeric_limits<uint64_t>::max();
        max_ = 0;
    }

    [[nodiscard]] uint64_t count() const noexcept { return count_; }
    [[nodiscard]] uint64_t last() const noexcept { return last_; }
    [[nodiscard]] uint64_t min_value() const noexcept { return count_ ? min_ : 0; }
    [[nodiscard]] uint64_t max_value() const noexcept { return max_; }

    [[nodiscard]] uint64_t value_at_percentile(double percentile) const noexcept {
        if (count_ == 0) return 0;
        const double clamped = std::clamp(percentile, 0.0, 100.0);
        uint64_t target = static_cast<uint64_t>(
            (clamped / 100.0) * static_cast<double>(count_) + 0.999999999);
        if (target == 0) target = 1;

        uint64_t cumulative = 0;
        for (std::size_t i = 0; i < TOTAL_BUCKETS; ++i) {
            cumulative += buckets_[i];
            if (cumulative >= target) {
                return std::clamp(bucket_midpoint(i), min_, max_);
            }
        }
        return max_;
    }

    [[nodiscard]] HDRSummary summarize() const noexcept {
        HDRSummary s;
        if (count_ == 0) return s;
        s.count = count_;
        s.last = last_;
        s.min = min_;
        s.max = max_;
        s.mean = sum_ / static_cast<double>(count_);
        s.p50 = value_at_percentile(50.0);
        s.p95 = value_at_percentile(95.0);
        s.p99 = value_at_percentile(99.0);
        s.p999 = value_at_percentile(99.9);
        return s;
    }

private:
    static std::size_t bucket_index(uint64_t value) noexcept {
        if (value < SUB_BUCKETS) {
            return static_cast<std::size_t>(value);
        }
        const int msb = std::bit_width(value) - 1;  // >= 4
        const std::size_t group = static_cast<std::size_t>(msb - static_cast<int>(SUB_BITS) + 1);
        if (group >= NUM_GROUPS) {
            return TOTAL_BUCKETS - 1;
        }
        const std::size_t shift = group - 1;
        const std::size_t sub = static_cast<std::size_t>((value >> shift) & (SUB_BUCKETS - 1));
        return (group << SUB_BITS) | sub;
    }

    static uint64_t bucket_midpoint(std::size_t idx) noexcept {
        if (idx < SUB_BUCKETS) {
            return static_cast<uint64_t>(idx);
        }
        const std::size_t group = idx >> SUB_BITS;
        const std::size_t sub = idx & (SUB_BUCKETS - 1);
        const std::size_t shift = group - 1;
        const uint64_t lo = static_cast<uint64_t>(SUB_BUCKETS + sub) << shift;
        const uint64_t half_step = (shift == 0) ? 0ULL : (uint64_t{1} << (shift - 1));
        return lo + half_step;
    }

    std::array<uint64_t, TOTAL_BUCKETS> buckets_{};
    uint64_t count_ = 0;
    uint64_t last_ = 0;
    double sum_ = 0.0;
    uint64_t min_ = std::numeric_limits<uint64_t>::max();
    uint64_t max_ = 0;
};

} // namespace maze::core
