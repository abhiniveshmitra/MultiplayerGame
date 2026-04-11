// ============================================================================
// Latency Benchmark — SPSC Queue Push/Pop
// ============================================================================
// Measures the push/pop latency of the lock-free SPSC queue at p50, p99, p999.
// This is the kind of microbenchmark HFT firms use to validate their infra.
// ============================================================================

#include "core/spsc_queue.h"
#include "core/clock.h"
#include "core/console.h"

#include <iostream>
#include <vector>
#include <algorithm>
#include <thread>
#include <chrono>
#include <cmath>
#include <numeric>

using maze::core::SPSCQueue;
using maze::core::HighResClock;

constexpr int N_SAMPLES = 10'000'000;
constexpr int WARMUP = 100'000;

void benchmark_spsc_latency() {
    SPSCQueue<uint64_t, 65536> q;
    std::vector<uint64_t> latencies;
    latencies.reserve(N_SAMPLES);

    std::cout << "=== SPSC Queue Latency Benchmark ===" << std::endl;
    std::cout << "Samples: " << N_SAMPLES << std::endl;
    std::cout << "Queue size: 65536" << std::endl;
    std::cout << std::endl;

    // Warmup
    for (int i = 0; i < WARMUP; ++i) {
        q.try_push(static_cast<uint64_t>(i));
        q.try_pop();
    }

    // The producer pushes a timestamp, the consumer measures the delta.
    // Since SPSC is single-producer/single-consumer, we alternate on one thread
    // for the tightest possible measurement.
    std::cout << "Running single-thread push/pop latency..." << std::endl;

    for (int i = 0; i < N_SAMPLES; ++i) {
        uint64_t start = HighResClock::now_ns();
        q.try_push(start);
        auto val = q.try_pop();
        uint64_t end = HighResClock::now_ns();

        if (val.has_value()) {
            latencies.push_back(end - start);
        }
    }

    // Sort for percentile calculation
    std::sort(latencies.begin(), latencies.end());

    auto percentile = [&](double p) -> uint64_t {
        std::size_t idx = static_cast<std::size_t>(p / 100.0 * latencies.size());
        idx = std::min(idx, latencies.size() - 1);
        return latencies[idx];
    };

    double mean = std::accumulate(latencies.begin(), latencies.end(), 0.0) / latencies.size();

    // Calculate standard deviation
    double sq_sum = 0;
    for (auto l : latencies) {
        sq_sum += (l - mean) * (l - mean);
    }
    double stddev = std::sqrt(sq_sum / latencies.size());

    std::cout << std::endl;
    std::cout << "  +----------------------------------------+" << std::endl;
    std::cout << "  |     SPSC Push/Pop Latency Results      |" << std::endl;
    std::cout << "  +----------------------------------------+" << std::endl;
    std::cout << "  |  Min:    " << latencies.front() << " ns" << std::endl;
    std::cout << "  |  Mean:   " << static_cast<uint64_t>(mean) << " ns" << std::endl;
    std::cout << "  |  StdDev: " << static_cast<uint64_t>(stddev) << " ns" << std::endl;
    std::cout << "  |  p50:    " << percentile(50) << " ns" << std::endl;
    std::cout << "  |  p90:    " << percentile(90) << " ns" << std::endl;
    std::cout << "  |  p95:    " << percentile(95) << " ns" << std::endl;
    std::cout << "  |  p99:    " << percentile(99) << " ns" << std::endl;
    std::cout << "  |  p99.9:  " << percentile(99.9) << " ns" << std::endl;
    std::cout << "  |  Max:    " << latencies.back() << " ns" << std::endl;
    std::cout << "  +----------------------------------------+" << std::endl;
}

void benchmark_cross_thread_latency() {
    constexpr int N = 1'000'000;
    SPSCQueue<uint64_t, 65536> q;
    std::vector<uint64_t> latencies;
    latencies.reserve(N);

    std::cout << std::endl;
    std::cout << "=== Cross-Thread SPSC Latency ===" << std::endl;
    std::cout << "Samples: " << N << std::endl;
    std::cout << std::endl;

    SPSCQueue<uint64_t, 65536> result_q;

    // Producer thread: push timestamps
    std::thread producer([&] {
        for (int i = 0; i < N; ++i) {
            uint64_t ts = HighResClock::now_ns();
            while (!q.try_push(ts)) {
                // Spin
            }
            // Small delay to avoid overwhelming the consumer
            for (volatile int j = 0; j < 10; ++j) {}
        }
    });

    // Consumer thread: measure arrival latency
    std::thread consumer([&] {
        int count = 0;
        while (count < N) {
            auto val = q.try_pop();
            if (val.has_value()) {
                uint64_t now = HighResClock::now_ns();
                result_q.try_push(now - *val);
                count++;
            }
        }
    });

    producer.join();
    consumer.join();

    // Collect results
    while (auto val = result_q.try_pop()) {
        latencies.push_back(*val);
    }

    std::sort(latencies.begin(), latencies.end());

    auto percentile = [&](double p) -> uint64_t {
        std::size_t idx = static_cast<std::size_t>(p / 100.0 * latencies.size());
        idx = std::min(idx, latencies.size() - 1);
        return latencies[idx];
    };

    double mean = std::accumulate(latencies.begin(), latencies.end(), 0.0) / latencies.size();

    std::cout << "  +----------------------------------------+" << std::endl;
    std::cout << "  |   Cross-Thread SPSC Latency Results    |" << std::endl;
    std::cout << "  +----------------------------------------+" << std::endl;
    std::cout << "  |  Min:    " << latencies.front() << " ns" << std::endl;
    std::cout << "  |  Mean:   " << static_cast<uint64_t>(mean) << " ns" << std::endl;
    std::cout << "  |  p50:    " << percentile(50) << " ns" << std::endl;
    std::cout << "  |  p90:    " << percentile(90) << " ns" << std::endl;
    std::cout << "  |  p99:    " << percentile(99) << " ns" << std::endl;
    std::cout << "  |  p99.9:  " << percentile(99.9) << " ns" << std::endl;
    std::cout << "  |  Max:    " << latencies.back() << " ns" << std::endl;
    std::cout << "  +----------------------------------------+" << std::endl;
}

int main() {
    maze::core::setup_console();

    std::cout << "HFT-Grade Latency Benchmark" << std::endl;
    std::cout << "===========================" << std::endl << std::endl;

    benchmark_spsc_latency();
    benchmark_cross_thread_latency();

    return 0;
}
