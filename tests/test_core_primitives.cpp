#include <gtest/gtest.h>
#include "core/cli_parse.h"
#include "core/clock.h"
#include "core/hdr_histogram.h"
#include "core/latency_stats.h"
#include "core/object_pool.h"
#include "core/protocol.h"
#include "core/slab_allocator.h"
#include "core/spsc_queue.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace maze::core;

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
    for (uint64_t i = 1; i <= 32; ++i) stats.record(i * 10);

    EXPECT_EQ(stats.count(), 16u);
    EXPECT_EQ(stats.total_samples(), 32u);
    EXPECT_EQ(stats.lifetime_min(), 10u);
    EXPECT_EQ(stats.lifetime_max(), 320u);

    const auto s = stats.summarize();
    EXPECT_EQ(s.min, 170u);
    EXPECT_EQ(s.max, 320u);
    EXPECT_GE(s.p50, s.min);
    EXPECT_LE(s.p50, s.p99);
    EXPECT_LE(s.p99, s.max);
}

TEST(HDRHistogram, ExactOutliersAndBoundedError) {
    HDRHistogram h;
    for (uint64_t i = 1; i <= 1000; ++i) h.record(i);
    h.record(500'000);  // Outlier never evicted!

    const auto s = h.summarize();
    EXPECT_EQ(s.count, 1001u);
    EXPECT_EQ(s.min, 1u);
    EXPECT_EQ(s.max, 500'000u);
    EXPECT_NEAR(static_cast<double>(s.p50), 501.0, 40.0);
    EXPECT_NEAR(static_cast<double>(s.p99), 991.0, 70.0);
    EXPECT_GE(s.p999, 990u);
}

TEST(SegregatedSlabAllocator, HitsAndFallbackThreadSafe) {
    SegregatedSlabAllocator slab;
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&] {
            for (int i = 0; i < 1000; ++i) {
                void* p1 = slab.allocate(40);
                void* p2 = slab.allocate(100);
                void* p3 = slab.allocate(1200);
                void* p4 = slab.allocate(4096);  // Fallback class
                ASSERT_NE(p1, nullptr);
                ASSERT_NE(p2, nullptr);
                ASSERT_NE(p3, nullptr);
                ASSERT_NE(p4, nullptr);
                slab.deallocate(p1);
                slab.deallocate(p2);
                slab.deallocate(p3);
                slab.deallocate(p4);
            }
        });
    }
    for (auto& w : workers) w.join();
    const auto st = slab.stats();
    EXPECT_EQ(st.total_allocs, 16000u);
    EXPECT_EQ(st.total_frees, 16000u);
    EXPECT_EQ(st.slab_hits, 12000u);
    EXPECT_EQ(st.fallback_allocs, 4000u);
}

TEST(ProtocolHardening, StrictPayloadLengthAndSanitization) {
    uint8_t buf[64]{};
    maze::proto::MoveMsg mv;
    mv.player_id = 1;
    mv.direction = maze::proto::Dir::Right;
    mv.sequence = 5;
    const auto len = maze::proto::serialize(buf, maze::proto::MsgType::Move, mv);
    EXPECT_NE(maze::proto::parse_payload_exact<maze::proto::MoveMsg>(buf, len), nullptr);

    // Corrupt payload_len header field -> must be rejected
    maze::proto::MsgHeader bad_hdr(maze::proto::MsgType::Move, 999);
    std::memcpy(buf, &bad_hdr, sizeof(bad_hdr));
    EXPECT_EQ(maze::proto::parse_payload_exact<maze::proto::MoveMsg>(buf, len), nullptr);

    // ANSI escape injection stripped
    char out[16]{};
    const char dirty[] = "\x1b[31mAlice\x1b[0m\n\r";
    maze::proto::sanitize_username(out, sizeof(out), dirty, sizeof(dirty) - 1);
    EXPECT_STREQ(out, "Alice");

    // Empty / control-only falls back to "Player"
    const char empty[] = "\x1b[2J\x07  ";
    maze::proto::sanitize_username(out, sizeof(out), empty, sizeof(empty) - 1);
    EXPECT_STREQ(out, "Player");
}

TEST(CliParse, StrictValidation) {
    int i = 0;
    EXPECT_TRUE(parse_int_range("42", 1, 100, i));
    EXPECT_EQ(i, 42);
    EXPECT_FALSE(parse_int_range("42abc", 1, 100, i));
    EXPECT_FALSE(parse_int_range("101", 1, 100, i));
    EXPECT_FALSE(parse_int_range("", 1, 100, i));

    uint16_t p = 0;
    EXPECT_TRUE(parse_u16_range("8080", 0, 65535, p));
    EXPECT_EQ(p, 8080u);
    EXPECT_FALSE(parse_u16_range("70000", 0, 65535, p));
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
