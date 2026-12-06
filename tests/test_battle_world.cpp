// ==============================================================================
// test_battle_world.cpp —— BattleWorld 确定性模拟测试（Phase 3：移动部分）
// ==============================================================================

#include <gtest/gtest.h>

#include "battle/BattleWorld.h"
#include "common/Constants.h"

namespace bs {
namespace {

TEST(BattleWorldMovementTest, TwentyTicksMoveExactDistance) {
    BattleWorld world;
    const PlayerEntity& init = world.AddPlayer(1, "p1", 0, 2);
    const float start_x = init.pos.x;

    // 连续 20 帧向右移动 (1, 0)：20 * 0.05s * 6.0/s = 6.0
    for (uint32_t seq = 1; seq <= 20; ++seq) {
        world.QueueInput(1, PlayerInput{seq, {1.0f, 0.0f}, {1.0f, 0.0f}, false});
        world.Step();
    }

    const PlayerEntity* after = world.FindPlayer(1);
    ASSERT_NE(after, nullptr);
    EXPECT_NEAR(after->pos.x - start_x, 6.0f, 1e-4f);
    EXPECT_EQ(after->last_processed_seq, 20u);
    EXPECT_EQ(world.ServerTick(), 20u);
}

TEST(BattleWorldMovementTest, InputBufferCapsAt4AndConsumesOnePerTick) {
    BattleWorld world;
    const float start_x = world.AddPlayer(1, "p1", 0, 2).pos.x;

    // 一次塞入 10 条输入，缓冲应只保留最新的 4 条 (seq 7, 8, 9, 10)
    for (uint32_t seq = 1; seq <= 10; ++seq) {
        world.QueueInput(1, PlayerInput{seq, {1.0f, 0.0f}, {1.0f, 0.0f}, false});
    }

    const PlayerEntity* p = world.FindPlayer(1);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->input_buffer.size(), kInputBufferMax);
    EXPECT_EQ(p->input_buffer.front().seq, 7u);
    EXPECT_EQ(p->input_buffer.back().seq, 10u);

    // 第 1 个 Tick 只消费 1 条 (seq=7)，移动 1 步 (0.3)
    world.Step();
    EXPECT_EQ(p->last_processed_seq, 7u);
    EXPECT_NEAR(p->pos.x - start_x, kPlayerSpeed * kDt, 1e-4f);
}

TEST(BattleWorldMovementTest, RepeatsLastMoveDirWhenBufferEmpty) {
    BattleWorld world;
    const float start_y = world.AddPlayer(1, "p1", 0, 2).pos.y;

    world.QueueInput(1, PlayerInput{1, {0.0f, 1.0f}, {0.0f, 1.0f}, false});
    world.Step();
    EXPECT_EQ(world.FindPlayer(1)->last_processed_seq, 1u);

    // 第 2 个 Tick 没有新输入，应沿用上次 move_dir=(0,1)，且 last_processed_seq 保持 1
    world.Step();
    const PlayerEntity* p = world.FindPlayer(1);
    EXPECT_EQ(p->last_processed_seq, 1u);
    EXPECT_NEAR(p->pos.y - start_y, 2.0f * kPlayerSpeed * kDt, 1e-4f);
}

TEST(BattleWorldMovementTest, DropsDuplicateOutOfOrderAndNormalizesSpeedHack) {
    BattleWorld world;
    const float start_x = world.AddPlayer(1, "p1", 0, 2).pos.x;

    // 发一个超速向量 (100, 0)，seq=5
    world.QueueInput(1, PlayerInput{5, {100.0f, 0.0f}, {1.0f, 0.0f}, false});
    // 发重复 seq=5 与乱序旧 seq=3，move=(0,-1)，均应被丢弃
    world.QueueInput(1, PlayerInput{5, {0.0f, -1.0f}, {1.0f, 0.0f}, false});
    world.QueueInput(1, PlayerInput{3, {0.0f, -1.0f}, {1.0f, 0.0f}, false});

    world.Step();
    const PlayerEntity* p = world.FindPlayer(1);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->last_processed_seq, 5u);
    EXPECT_NEAR(p->pos.x - start_x, kPlayerSpeed * kDt, 1e-4f);
}

}  // namespace
}  // namespace bs
