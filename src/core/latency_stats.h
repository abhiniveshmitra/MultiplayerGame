#pragma once
// ============================================================================
// Fixed-Size Latency Statistics — Zero-allocation rolling percentile tracker
// ============================================================================
// Recording is O(1) (single ring-buffer write + min/max update).
// Summary computation sorts a stack copy — call off the hot path (e.g., HUD
// refresh, periodic telemetry, or benchmark end).
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace maze::core {

struct LatencySummary {
    std::size_t count = 0;
    uint64_t last = 0;
    uint64_t min = 0;
    uint64_t max = 0;
    double mean = 0.0;
    double stddev = 0.0;
    uint64_t p50 = 0;
    uint64_t p95 = 0;
    uint64_t p99 = 0;
    uint64_t p999 = 0;
};

template<std::size_t WindowSize = 256>
class LatencyStats {
    static_assert(WindowSize > 0, "WindowSize must be > 0");
    static_assert((WindowSize & (WindowSize - 1)) == 0,
                  "WindowSize must be a power of two");

public:
    void record(uint64_t sample) noexcept {
        samples_[write_idx_] = sample;
        write_idx_ = (write_idx_ + 1) & MASK;
        last_ = sample;
        if (count_ < WindowSize) {
            ++count_;
        }
        ++total_samples_;
        if (sample < lifetime_min_) lifetime_min_ = sample;
        if (sample > lifetime_max_) lifetime_max_ = sample;
    }

    void reset() noexcept {
        write_idx_ = 0;
        count_ = 0;
        total_samples_ = 0;
        last_ = 0;
        lifetime_min_ = std::numeric_limits<uint64_t>::max();
        lifetime_max_ = 0;
    }

    [[nodiscard]] std::size_t count() const noexcept { return count_; }
    [[nodiscard]] uint64_t total_samples() const noexcept { return total_samples_; }
    [[nodiscard]] uint64_t last() const noexcept { return last_; }
    [[nodiscard]] uint64_t lifetime_min() const noexcept {
        return count_ ? lifetime_min_ : 0;
    }
    [[nodiscard]] uint64_t lifetime_max() const noexcept { return lifetime_max_; }

    [[nodiscard]] LatencySummary summarize() const noexcept {
        LatencySummary s;
        if (count_ == 0) return s;

        std::array<uint64_t, WindowSize> sorted{};
        double sum = 0.0;
        for (std::size_t i = 0; i < count_; ++i) {
            sorted[i] = samples_[i];
            sum += static_cast<double>(samples_[i]);
        }

        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count_));

        s.count = count_;
        s.last = last_;
        s.min = sorted[0];
        s.max = sorted[count_ - 1];
        s.mean = sum / static_cast<double>(count_);

        double sq_sum = 0.0;
        for (std::size_t i = 0; i < count_; ++i) {
            const double diff = static_cast<double>(sorted[i]) - s.mean;
            sq_sum += diff * diff;
        }
        s.stddev = std::sqrt(sq_sum / static_cast<double>(count_));

        auto pct = [&](double p) -> uint64_t {
            const std::size_t idx = std::min(
                static_cast<std::size_t>(p / 100.0 * static_cast<double>(count_)),
                count_ - 1);
            return sorted[idx];
        };

        s.p50 = pct(50.0);
        s.p95 = pct(95.0);
        s.p99 = pct(99.0);
        s.p999 = pct(99.9);
        return s;
    }

private:
    static constexpr std::size_t MASK = WindowSize - 1;

    std::array<uint64_t, WindowSize> samples_{};
    std::size_t write_idx_ = 0;
    std::size_t count_ = 0;
    uint64_t total_samples_ = 0;
    uint64_t last_ = 0;
    uint64_t lifetime_min_ = std::numeric_limits<uint64_t>::max();
    uint64_t lifetime_max_ = 0;
};

} // namespace maze::core
