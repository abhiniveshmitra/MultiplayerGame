#include <gtest/gtest.h>
#include "core/seqlock.h"
#include <thread>
#include <vector>
#include <atomic>

using maze::core::SeqLock;

struct TestData {
    uint64_t a;
    uint64_t b;
    uint64_t c;
    uint64_t d;
};

TEST(SeqLock, BasicReadWrite) {
    TestData initial{1, 2, 3, 4};
    SeqLock<TestData> sl(initial);

    auto result = sl.load();
    EXPECT_EQ(result.a, 1);
    EXPECT_EQ(result.b, 2);
    EXPECT_EQ(result.c, 3);
    EXPECT_EQ(result.d, 4);
}

TEST(SeqLock, WriteUpdatesValue) {
    SeqLock<TestData> sl;

    TestData data{10, 20, 30, 40};
    sl.store(data);

    auto result = sl.load();
    EXPECT_EQ(result.a, 10);
    EXPECT_EQ(result.b, 20);
    EXPECT_EQ(result.c, 30);
    EXPECT_EQ(result.d, 40);
}

TEST(SeqLock, ConcurrentReadWrite_NoTornReads) {
    constexpr int N_WRITES = 500'000;

    SeqLock<TestData> sl;
    std::atomic<bool> done{false};
    std::atomic<int> torn_reads{0};

    // Writer thread: writes increasing values where a==b==c==d
    std::thread writer([&] {
        for (int i = 1; i <= N_WRITES; ++i) {
            TestData data;
            data.a = static_cast<uint64_t>(i);
            data.b = static_cast<uint64_t>(i);
            data.c = static_cast<uint64_t>(i);
            data.d = static_cast<uint64_t>(i);
            sl.store(data);
        }
        done = true;
    });

    // Multiple reader threads: verify consistency (a == b == c == d)
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r) {
        readers.emplace_back([&] {
            while (!done.load(std::memory_order_relaxed)) {
                TestData result = sl.load();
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
    EXPECT_EQ(sl.sequence(), 2u);  // Two increments per write

    sl.store(2);
    EXPECT_EQ(sl.sequence(), 4u);
}

TEST(SeqLock, SingleIntValue) {
    SeqLock<int> sl(42);
    EXPECT_EQ(sl.load(), 42);

    sl.store(100);
    EXPECT_EQ(sl.load(), 100);
}
