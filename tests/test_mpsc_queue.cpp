#include <gtest/gtest.h>
#include "core/mpsc_queue.h"
#include <thread>
#include <vector>
#include <set>
#include <string>
#include <atomic>

using maze::core::MPSCQueue;

TEST(MPSCQueue, SingleProducerSingleItem) {
    MPSCQueue<int> q;
    EXPECT_TRUE(q.empty());

    q.push(42);
    EXPECT_FALSE(q.empty());

    auto val = q.try_pop();
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, 42);
}

TEST(MPSCQueue, OrderPreservedSingleProducer) {
    MPSCQueue<int> q;
    for (int i = 0; i < 100; ++i) {
        q.push(i);
    }
    for (int i = 0; i < 100; ++i) {
        auto val = q.try_pop();
        ASSERT_TRUE(val.has_value()) << "Missing at index " << i;
        EXPECT_EQ(*val, i);
    }
}

TEST(MPSCQueue, MultiProducerAllReceived) {
    constexpr int N_PRODUCERS = 4;
    constexpr int N_ITEMS_PER_PRODUCER = 100'000;
    constexpr int N_TOTAL = N_PRODUCERS * N_ITEMS_PER_PRODUCER;

    MPSCQueue<int> q;
    std::atomic<int> producers_done{0};

    // Each producer pushes unique values: producer_id * N_ITEMS + i
    std::vector<std::thread> producers;
    for (int p = 0; p < N_PRODUCERS; ++p) {
        producers.emplace_back([&q, p, &producers_done] {
            for (int i = 0; i < N_ITEMS_PER_PRODUCER; ++i) {
                q.push(p * N_ITEMS_PER_PRODUCER + i);
            }
            producers_done.fetch_add(1, std::memory_order_release);
        });
    }

    // Consumer: collect all items
    std::vector<int> consumed;
    consumed.reserve(N_TOTAL);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < N_TOTAL) {
            auto val = q.try_pop();
            if (val.has_value()) {
                consumed.push_back(*val);
            } else if (producers_done.load(std::memory_order_acquire) == N_PRODUCERS) {
                // Producers are done but items may still be in flight — try a few more times
                int retries = 1000;
                while (retries-- > 0) {
                    val = q.try_pop();
                    if (val.has_value()) {
                        consumed.push_back(*val);
                        retries = 1000;  // Reset on success
                    }
                    std::this_thread::yield();
                }
                break;
            } else {
                std::this_thread::yield();
            }
        }
    });

    for (auto& t : producers) t.join();
    consumer.join();

    // Verify all items received (order not guaranteed across producers)
    ASSERT_EQ(consumed.size(), static_cast<std::size_t>(N_TOTAL));

    std::set<int> unique_vals(consumed.begin(), consumed.end());
    EXPECT_EQ(unique_vals.size(), static_cast<std::size_t>(N_TOTAL));
}

TEST(MPSCQueue, EmptyPop) {
    MPSCQueue<int> q;
    auto val = q.try_pop();
    EXPECT_FALSE(val.has_value());
}

TEST(MPSCQueue, StringValues) {
    MPSCQueue<std::string> q;
    q.push("hello");
    q.push("world");

    auto v1 = q.try_pop();
    auto v2 = q.try_pop();
    ASSERT_TRUE(v1.has_value());
    ASSERT_TRUE(v2.has_value());
    EXPECT_EQ(*v1, "hello");
    EXPECT_EQ(*v2, "world");
}
