// ==============================================================================
// test_safe_queue.cpp —— SafeQueue 多线程并发压力测试
//
// 验证重点：
//   4 个生产者线程各自向队列 Push 100,000 个整数，1 个消费者线程不断 SwapAll()，
//   验证在高频并发争抢下：既没有元素丢失、也没有重复消费或内存损坏。
// ==============================================================================

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include "common/SafeQueue.h"

namespace bs {
namespace {

TEST(SafeQueueTest, SingleThreadBasic) {
    SafeQueue<int> q;
    EXPECT_EQ(q.Size(), 0u);
    EXPECT_TRUE(q.SwapAll().empty());

    q.Push(10);
    q.Push(20);
    q.Push(30);
    EXPECT_EQ(q.Size(), 3u);

    auto items = q.SwapAll();
    EXPECT_EQ(items, (std::vector<int>{10, 20, 30}));
    EXPECT_EQ(q.Size(), 0u);
    EXPECT_TRUE(q.SwapAll().empty());
}

TEST(SafeQueueTest, MultiProducerSingleConsumer) {
    constexpr uint64_t kProducers = 4;
    constexpr uint64_t kPerProducer = 100000;
    constexpr uint64_t kTotalCount = kProducers * kPerProducer;

    SafeQueue<uint64_t> q;
    std::atomic<uint64_t> done_producers{0};

    // 启动 4 个生产者线程，各自依次推入 1 ~ 100,000
    std::vector<std::thread> producers;
    producers.reserve(kProducers);
    for (uint64_t t = 0; t < kProducers; ++t) {
        producers.emplace_back([&q, &done_producers]() {
            for (uint64_t i = 1; i <= kPerProducer; ++i) {
                q.Push(i);
            }
            done_producers.fetch_add(1, std::memory_order_release);
        });
    }

    // 消费者线程不断 SwapAll() 直到所有生产者完成且队列彻底清空
    uint64_t consumed_count = 0;
    uint64_t consumed_sum = 0;
    while (true) {
        auto batch = q.SwapAll();
        for (uint64_t v : batch) {
            ++consumed_count;
            consumed_sum += v;
        }
        if (batch.empty() &&
            done_producers.load(std::memory_order_acquire) == kProducers &&
            q.Size() == 0) {
            break;
        }
        if (batch.empty()) {
            std::this_thread::yield();
        }
    }

    for (auto& th : producers) {
        th.join();
    }

    const uint64_t expected_sum = kProducers * (kPerProducer * (kPerProducer + 1) / 2);
    EXPECT_EQ(consumed_count, kTotalCount);
    EXPECT_EQ(consumed_sum, expected_sum);
}

}  // namespace
}  // namespace bs
