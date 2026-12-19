#include <gtest/gtest.h>
#include "core/seqlock.h"
#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using maze::core::SeqLock;

struct TestData {
    uint64_t a;
    uint64_t b;
    uint64_t c;
    uint64_t d;
};

struct OddSizeData {
    uint8_t bytes[13];
};

TEST(SeqLock, BasicReadWrite) {
    TestData initial{1, 2, 3, 4};
    SeqLock<TestData> sl(initial);

    auto result = sl.load();
    EXPECT_EQ(result.a, 1u);
    EXPECT_EQ(result.b, 2u);
    EXPECT_EQ(result.c, 3u);
    EXPECT_EQ(result.d, 4u);
}

TEST(SeqLock, WriteUpdatesValue) {
    SeqLock<TestData> sl;
    sl.store({10, 20, 30, 40});

    auto result = sl.load();
    EXPECT_EQ(result.a, 10u);
    EXPECT_EQ(result.b, 20u);
    EXPECT_EQ(result.c, 30u);
    EXPECT_EQ(result.d, 40u);
}

TEST(SeqLock, TryLoadIfNewer) {
    SeqLock<TestData> sl;
    uint32_t last_seq = sl.sequence();
    TestData out{};

    EXPECT_FALSE(sl.try_load_if_newer(last_seq, out));

    sl.store({7, 8, 9, 10});
    EXPECT_TRUE(sl.try_load_if_newer(last_seq, out));
    EXPECT_EQ(out.a, 7u);
    EXPECT_EQ(out.d, 10u);

    // No new write -> false
    EXPECT_FALSE(sl.try_load_if_newer(last_seq, out));
}

TEST(SeqLock, OddSizedStruct) {
    SeqLock<OddSizeData> sl;
    OddSizeData d{};
    for (uint8_t i = 0; i < 13; ++i) d.bytes[i] = static_cast<uint8_t>(i + 1);
    sl.store(d);

    OddSizeData out{};
    sl.load(out);
    EXPECT_EQ(std::memcmp(d.bytes, out.bytes, sizeof(d.bytes)), 0);
}

TEST(SeqLock, ConcurrentReadWrite_NoTornReads) {
    constexpr int N_WRITES = 500'000;

    SeqLock<TestData> sl;
    std::atomic<bool> done{false};
    std::atomic<int> torn_reads{0};

    std::thread writer([&] {
        for (int i = 1; i <= N_WRITES; ++i) {
            const auto v = static_cast<uint64_t>(i);
            sl.store({v, v, v, v});
        }
        done.store(true, std::memory_order_release);
    });

    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r) {
        readers.emplace_back([&] {
            TestData result{};
            while (!done.load(std::memory_order_acquire)) {
                sl.load(result);
                if (result.a != result.b || result.b != result.c || result.c != result.d) {
                    torn_reads.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    writer.join();
    for (auto& t : readers) t.join();

    EXPECT_EQ(torn_reads.load(), 0) << "Torn reads detected!";
}

TEST(SeqLock, SequenceMonotonic) {
    SeqLock<int> sl;
    EXPECT_EQ(sl.sequence(), 0u);

    sl.store(1);
    EXPECT_EQ(sl.sequence(), 2u);

    sl.store(2);
    EXPECT_EQ(sl.sequence(), 4u);
}
