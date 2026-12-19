#include <gtest/gtest.h>
#include "core/clock.h"
#include "core/latency_stats.h"
#include "core/object_pool.h"
#include "core/spsc_queue.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using maze::core::HighResClock;
using maze::core::LatencyStats;
using maze::core::ObjectPool;
using maze::core::SPSCQueue;

TEST(ObjectPool, AllocateExhaustAndReuse) {
    ObjectPool<int, 4> pool;
    int* p0 = pool.allocate(10);
    int* p1 = pool.allocate(20);
    int* p2 = pool.allocate(30);
    int* p3 = pool.allocate(40);
    ASSERT_NE(p0, nullptr);
    ASSERT_NE(p1, nullptr);
    ASSERT_NE(p2, nullptr);
    ASSERT_NE(p3, nullptr);
    EXPECT_EQ(pool.allocate(50), nullptr);

    EXPECT_EQ(*p0 + *p1 + *p2 + *p3, 100);
    pool.deallocate(p1);
    int* p4 = pool.allocate(99);
    ASSERT_NE(p4, nullptr);
    EXPECT_EQ(*p4, 99);

    pool.deallocate(p0);
    pool.deallocate(p2);
    pool.deallocate(p3);
    pool.deallocate(p4);
}

TEST(ObjectPool, MultiThreadedABAStress) {
    struct Item {
        uint64_t owner;
        uint64_t seq;
    };

    ObjectPool<Item, 64> pool;
    std::atomic<int> corruption{0};
    std::vector<std::thread> threads;

    for (uint64_t t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (uint64_t i = 0; i < 50'000; ++i) {
                Item* ptr = pool.allocate(Item{t, i});
                if (!ptr) {
                    std::this_thread::yield();
                    continue;
                }
                if (ptr->owner != t || ptr->seq != i) {
                    corruption.fetch_add(1, std::memory_order_relaxed);
                }
                pool.deallocate(ptr);
            }
        });
    }

    for (auto& th : threads) th.join();
    EXPECT_EQ(corruption.load(), 0);
}

TEST(LatencyStats, PercentilesAndWraparound) {
    LatencyStats<16> stats;
    EXPECT_EQ(stats.count(), 0u);

    for (uint64_t i = 1; i <= 32; ++i) {
        stats.record(i * 10);
    }

    EXPECT_EQ(stats.count(), 16u);
    EXPECT_EQ(stats.total_samples(), 32u);
    EXPECT_EQ(stats.lifetime_min(), 10u);
    EXPECT_EQ(stats.lifetime_max(), 320u);

    const auto s = stats.summarize();
    // Window holds 170..320
    EXPECT_EQ(s.min, 170u);
    EXPECT_EQ(s.max, 320u);
    EXPECT_GE(s.p50, s.min);
    EXPECT_LE(s.p50, s.p99);
    EXPECT_LE(s.p99, s.max);
}

TEST(HighResClock, MonotonicAndCalibrated) {
    const auto& cal = HighResClock::calibrate(4);
    if (cal.use_tsc) {
        EXPECT_GT(cal.freq_hz, 0u);
        EXPECT_GT(cal.mult_q32, 0u);
    }

    uint64_t prev = HighResClock::now_ns();
    for (int i = 0; i < 1000; ++i) {
        const uint64_t now = HighResClock::now_ns();
        EXPECT_GE(now, prev);
        prev = now;
    }
}

TEST(SPSCQueue, ZeroCopyPopAndEmplace) {
    SPSCQueue<std::string, 8> q;
    EXPECT_TRUE(q.try_emplace("alpha"));
    EXPECT_TRUE(q.try_emplace(3, 'z'));

    std::string out;
    ASSERT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, "alpha");
    ASSERT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, "zzz");
    EXPECT_FALSE(q.try_pop(out));
}
