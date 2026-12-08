// ==============================================================================
// test_object_pool.cpp —— ObjectPool 与 BufferPool 单元测试
// ==============================================================================

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>
#include <vector>

#include "battle/Entity.h"
#include "common/ObjectPool.h"
#include "protocol/BufferPool.h"
#include "protocol/PacketCodec.h"

namespace bs {
namespace {

TEST(ObjectPoolTest, ReusesReleasedMemoryAndExpandsChunks) {
    ObjectPool<BulletEntity, 4> pool;
    EXPECT_EQ(pool.Capacity(), 4u);
    EXPECT_EQ(pool.InUseCount(), 0u);
    EXPECT_EQ(pool.FreeCount(), 4u);

    // 借出后立刻归还，下一次借出必须复用同一块地址
    BulletEntity* b1 = pool.Acquire();
    b1->bullet_id = 99;
    pool.Release(b1);
    EXPECT_EQ(pool.InUseCount(), 0u);

    BulletEntity* b2 = pool.Acquire();
    EXPECT_EQ(b2, b1);  // 地址完全相同，零堆分配复用
    pool.Release(b2);

    // 连续借出 10 个，跨 3 个 Chunk（4 * 3 = 12）
    std::vector<BulletEntity*> active;
    for (int i = 0; i < 10; ++i) {
        BulletEntity* b = pool.Acquire();
        b->bullet_id = static_cast<uint32_t>(i + 1);
        active.push_back(b);
    }
    EXPECT_EQ(pool.Capacity(), 12u);
    EXPECT_EQ(pool.InUseCount(), 10u);
    EXPECT_EQ(pool.FreeCount(), 2u);

    for (BulletEntity* b : active) {
        pool.Release(b);
    }
    EXPECT_EQ(pool.InUseCount(), 0u);
    EXPECT_EQ(pool.FreeCount(), 12u);
}

TEST(BufferPoolTest, IntrusiveRefCountingAndReuse) {
    auto& pool = BufferPool::Instance();
    const uint64_t hits_before = pool.ReuseHits();

    {
        BufferPtr p1(pool.Acquire(64));
        ASSERT_TRUE(p1);
        EXPECT_EQ(p1->size(), 64u);

        // 拷贝构造增加引用计数，移动不增加
        BufferPtr p2 = p1;
        BufferPtr p3 = std::move(p2);
        EXPECT_FALSE(p2);
        EXPECT_TRUE(p3);
        EXPECT_EQ(p1.get(), p3.get());
    }
    // p1 和 p3 全部析构后，节点应已自动归还池中
    EXPECT_GE(pool.PooledCount(), 1u);

    // 再次申请中等大小包时应直接命中复用
    {
        BufferPtr p4(pool.Acquire(128));
        EXPECT_GE(pool.ReuseHits(), hits_before + 1);
    }
}

TEST(BufferPoolTest, OversizedBufferIsNotPooled) {
    auto& pool = BufferPool::Instance();
    const size_t pooled_before = pool.PooledCount();

    {
        // 超过 kMaxPooledCapacity (8192) 的大包不回池，直接释放
        BufferPtr big(pool.Acquire(BufferPool::kMaxPooledCapacity + 1024));
        EXPECT_EQ(big->size(), BufferPool::kMaxPooledCapacity + 1024);
    }
    EXPECT_EQ(pool.PooledCount(), pooled_before);
}

TEST(BufferPoolTest, MultiThreadAcquireCopyAndRelease) {
    constexpr int kThreads = 4;
    constexpr int kIters = 5000;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([]() {
            for (int i = 0; i < kIters; ++i) {
                BufferPtr buf = EncodeRaw(1000, reinterpret_cast<const uint8_t*>("hello"), 5);
                ASSERT_TRUE(buf);
                BufferPtr copy = buf;
                EXPECT_EQ(copy->size(), 11u);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
}

}  // namespace
}  // namespace bs
