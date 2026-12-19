#include <gtest/gtest.h>
#include "core/spsc_queue.h"
#include <thread>
#include <vector>
#include <string>
#include <numeric>

using maze::core::SPSCQueue;

TEST(SPSCQueue, PushPopSingle) {
    SPSCQueue<int, 16> q;
    EXPECT_TRUE(q.empty());
    EXPECT_TRUE(q.try_push(42));
    EXPECT_FALSE(q.empty());

    auto val = q.try_pop();
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, 42);
    EXPECT_TRUE(q.empty());
}

TEST(SPSCQueue, FullQueue) {
    SPSCQueue<int, 4> q;  // Capacity = 3 (N-1)
    EXPECT_TRUE(q.try_push(1));
    EXPECT_TRUE(q.try_push(2));
    EXPECT_TRUE(q.try_push(3));
    EXPECT_FALSE(q.try_push(4));  // Should fail — full
}

TEST(SPSCQueue, OrderPreserved) {
    SPSCQueue<int, 128> q;
    for (int i = 0; i < 100; ++i) {
        EXPECT_TRUE(q.try_push(i));
    }
    for (int i = 0; i < 100; ++i) {
        auto val = q.try_pop();
        ASSERT_TRUE(val.has_value());
        EXPECT_EQ(*val, i);
    }
}

TEST(SPSCQueue, ConcurrentProducerConsumer) {
    constexpr int N_ITEMS = 1'000'000;
    SPSCQueue<int, 8192> q;

    std::vector<int> consumed;
    consumed.reserve(N_ITEMS);

    // Producer thread
    std::thread producer([&] {
        for (int i = 0; i < N_ITEMS; ++i) {
            while (!q.try_push(i)) {
                // Spin — queue full
                std::this_thread::yield();
            }
        }
    });

    // Consumer thread
    std::thread consumer([&] {
        int count = 0;
        while (count < N_ITEMS) {
            auto val = q.try_pop();
            if (val.has_value()) {
                consumed.push_back(*val);
                count++;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    // Verify all items received in order
    ASSERT_EQ(consumed.size(), static_cast<std::size_t>(N_ITEMS));
    for (int i = 0; i < N_ITEMS; ++i) {
        EXPECT_EQ(consumed[i], i) << "Mismatch at index " << i;
    }
}

TEST(SPSCQueue, MoveSemantics) {
    SPSCQueue<std::string, 16> q;
    std::string s = "hello world";
    EXPECT_TRUE(q.try_push(std::move(s)));

    auto val = q.try_pop();
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "hello world");
}

TEST(SPSCQueue, SizeApprox) {
    SPSCQueue<int, 64> q;
    EXPECT_EQ(q.size_approx(), 0u);

    q.try_push(1);
    q.try_push(2);
    q.try_push(3);
    EXPECT_EQ(q.size_approx(), 3u);

    q.try_pop();
    EXPECT_EQ(q.size_approx(), 2u);
}
