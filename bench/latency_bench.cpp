// ============================================================================
// HFT-Grade Core Primitives Benchmark Suite
// ============================================================================
// Measures:
//   1. Calibrated HighResClock::now_ns() overhead
//   2. SPSC single-thread push/pop latency (cached index + zero-copy try_pop)
//   3. SPSC cross-thread ping-pong round-trip latency (true one-way = RTT/2)
//   4. SeqLock<1188B> snapshot read latency under concurrent writer load
//   5. ObjectPool allocate/deallocate cycle latency
// ============================================================================

#include "core/clock.h"
#include "core/console.h"
#include "core/cpu_hint.h"
#include "core/latency_stats.h"
#include "core/object_pool.h"
#include "core/protocol.h"
#include "core/seqlock.h"
#include "core/spsc_queue.h"

#include <atomic>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <thread>

using maze::core::HighResClock;
using maze::core::LatencyStats;
using maze::core::ObjectPool;
using maze::core::SeqLock;
using maze::core::SPSCQueue;

namespace {

void print_stats(const char* title, const maze::core::LatencySummary& s, const char* unit = "ns") {
    std::cout << "\n  +----------------------------------------------+\n"
              << "  | " << std::left << std::setw(44) << title << " |\n"
              << "  +----------------------------------------------+\n"
              << "  |  Min:    " << std::setw(10) << s.min   << " " << unit << '\n'
              << "  |  Mean:   " << std::setw(10) << std::fixed << std::setprecision(1) << s.mean << " " << unit << '\n'
              << "  |  p50:    " << std::setw(10) << s.p50   << " " << unit << '\n'
              << "  |  p95:    " << std::setw(10) << s.p95   << " " << unit << '\n'
              << "  |  p99:    " << std::setw(10) << s.p99   << " " << unit << '\n'
              << "  |  p99.9:  " << std::setw(10) << s.p999  << " " << unit << '\n'
              << "  |  Max:    " << std::setw(10) << s.max   << " " << unit << '\n'
              << "  +----------------------------------------------+\n";
}

void bench_clock_overhead() {
    constexpr int SAMPLES = 65536;
    LatencyStats<4096> stats;
    for (int i = 0; i < 4096; ++i) (void)HighResClock::now_ns();
    for (int i = 0; i < SAMPLES; ++i) {
        const uint64_t t0 = HighResClock::now_ns();
        const uint64_t t1 = HighResClock::now_ns();
        stats.record(t1 - t0);
    }
    print_stats("HighResClock::now_ns() Back-to-Back", stats.summarize());
}

void bench_spsc_single_thread() {
    constexpr int SAMPLES = 1'000'000;
    SPSCQueue<uint64_t, 65536> q;
    LatencyStats<4096> stats;

    for (int i = 0; i < 10'000; ++i) {
        (void)q.try_push(static_cast<uint64_t>(i));
        uint64_t out = 0;
        (void)q.try_pop(out);
    }

    uint64_t out = 0;
    for (int i = 0; i < SAMPLES; ++i) {
        const uint64_t start = HighResClock::now_ns();
        (void)q.try_push(start);
        (void)q.try_pop(out);
        const uint64_t end = HighResClock::now_ns();
        stats.record(end - start);
    }
    print_stats("SPSC Single-Thread Push+Pop (zero-copy)", stats.summarize());
}

void bench_spsc_ping_pong() {
    constexpr int ROUND_TRIPS = 200'000;
    SPSCQueue<uint64_t, 1024> ping_q;
    SPSCQueue<uint64_t, 1024> pong_q;
    LatencyStats<4096> rtt_stats;

    std::thread responder([&] {
        uint64_t val = 0;
        for (int i = 0; i < ROUND_TRIPS; ++i) {
            while (!ping_q.try_pop(val)) {
                maze::core::cpu_pause();
            }
            while (!pong_q.try_push(val)) {
                maze::core::cpu_pause();
            }
        }
    });

    uint64_t echoed = 0;
    for (int i = 0; i < ROUND_TRIPS; ++i) {
        const uint64_t start = HighResClock::now_ns();
        while (!ping_q.try_push(start)) {
            maze::core::cpu_pause();
        }
        while (!pong_q.try_pop(echoed)) {
            maze::core::cpu_pause();
        }
        const uint64_t end = HighResClock::now_ns();
        if (i >= 1000) {
            rtt_stats.record(end - start);
        }
    }

    responder.join();
    print_stats("SPSC Cross-Thread Ping-Pong RTT", rtt_stats.summarize());
}

void bench_seqlock_snapshot() {
    struct BenchSnapshot {
        maze::proto::StateSnapHeader header{};
        maze::proto::PlayerState players[maze::proto::MAX_PLAYERS]{};
    };
    using Snap = BenchSnapshot;
    SeqLock<Snap> sl;
    std::atomic<bool> stop{false};
    LatencyStats<4096> read_stats;

    std::thread writer([&] {
        Snap s{};
        uint32_t tick = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            s.header.tick = ++tick;
            sl.store(s);
            maze::core::cpu_pause();
        }
    });

    Snap out{};
    for (int i = 0; i < 100'000; ++i) {
        const uint64_t t0 = HighResClock::now_ns();
        sl.load(out);
        const uint64_t t1 = HighResClock::now_ns();
        read_stats.record(t1 - t0);
    }

    stop.store(true, std::memory_order_release);
    writer.join();
    print_stats("SeqLock<1188B> Read Under Writer Load", read_stats.summarize());
}

void bench_object_pool() {
    ObjectPool<uint64_t, 1024> pool;
    LatencyStats<4096> stats;

    for (int i = 0; i < 200'000; ++i) {
        const uint64_t t0 = HighResClock::now_ns();
        uint64_t* p = pool.allocate(static_cast<uint64_t>(i));
        pool.deallocate(p);
        const uint64_t t1 = HighResClock::now_ns();
        stats.record(t1 - t0);
    }
    print_stats("ObjectPool<8B> Allocate + Deallocate", stats.summarize());
}

} // namespace

int main() {
    maze::core::setup_console();
    const auto& cal = HighResClock::calibrate();

    std::cout << "HFT Maze v2 — Core Primitive Latency Benchmark\n"
              << "==============================================\n"
              << "Clock source: " << (cal.use_tsc ? "TSC" : "steady_clock");
    if (cal.use_tsc) {
        std::cout << " @ " << std::fixed << std::setprecision(2)
                  << (static_cast<double>(cal.freq_hz) / 1.0e9) << " GHz";
    }
    std::cout << '\n';

    bench_clock_overhead();
    bench_spsc_single_thread();
    bench_spsc_ping_pong();
    bench_seqlock_snapshot();
    bench_object_pool();

    return 0;
}
