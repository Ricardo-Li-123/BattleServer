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

TEST(BattleWorldCombatTest, FireCooldownSpawns3BulletsIn20Ticks) {
    BattleWorld world;
    world.AddPlayer(1, "p1", 0, 2);  // (25, 50)
    // 只有 1 名玩家时只测子弹生成与冷却；为了不让子弹中途打到别人，不加第 2 名玩家
    uint32_t seq = 1;
    for (int t = 0; t < 20; ++t) {
        world.QueueInput(1, PlayerInput{seq++, {0.0f, 0.0f}, {1.0f, 0.0f}, true});
        world.Step();
        if (t == 0) {
            EXPECT_EQ(world.Bullets().size(), 1u);  // 第 0 Tick 第 1 颗
        } else if (t == 7) {
            EXPECT_EQ(world.Bullets().size(), 1u);  // 第 7 Tick 仍在冷却
        } else if (t == 8) {
            EXPECT_EQ(world.Bullets().size(), 2u);  // 第 8 Tick 第 2 颗
        } else if (t == 15) {
            EXPECT_EQ(world.Bullets().size(), 2u);
        } else if (t == 16) {
            EXPECT_EQ(world.Bullets().size(), 3u);  // 第 16 Tick 第 3 颗
        }
    }
    EXPECT_EQ(world.Bullets().size(), 3u);
    // 确保子弹不会命中发射者本人
    EXPECT_EQ(world.FindPlayer(1)->hp, kPlayerHp);
}

TEST(BattleWorldCombatTest, BulletExpiresAfterTtlAndOutOfBounds) {
    // 1. TTL 测试：从 (25,50) 向右射出，59 Tick 后仍在场，第 60 Tick 消失
    {
        BattleWorld world;
        world.AddPlayer(1, "p1", 0, 2);
        world.QueueInput(1, PlayerInput{1, {0.0f, 0.0f}, {1.0f, 0.0f}, true});
        world.Step();  // Tick 1: 已飞行 1 步，剩余 ttl = 59
        ASSERT_EQ(world.Bullets().size(), 1u);

        for (uint32_t i = 1; i < kBulletTtlTicks - 1; ++i) {
            world.Step();
        }
        EXPECT_EQ(world.Bullets().size(), 1u);  // 第 59 Tick 仍存在
        world.Step();
        EXPECT_TRUE(world.Bullets().empty());   // 第 60 Tick TTL 归零消失
    }

    // 2. 出界测试：从 (25,50) 向左射出，飞行约 28 Tick 即超过 x < 0 出界销毁
    {
        BattleWorld world;
        world.AddPlayer(1, "p1", 0, 2);
        world.QueueInput(1, PlayerInput{1, {0.0f, 0.0f}, {-1.0f, 0.0f}, true});
        for (int i = 0; i < 30; ++i) {
            world.Step();
        }
        EXPECT_TRUE(world.Bullets().empty());
    }
}

TEST(BattleWorldCombatTest, HitReducesHpAndFiveHitsKillWinner) {
    BattleWorld world;
    world.AddPlayer(1, "shooter", 0, 2);  // (25, 50)
    world.AddPlayer(2, "target", 1, 2);   // (75, 50)

    // 先让 shooter 走到距离 target 约 10 单位处（x ≈ 65）
    uint32_t seq = 1;
    for (int i = 0; i < 133; ++i) {
        world.QueueInput(1, PlayerInput{seq++, {1.0f, 0.0f}, {1.0f, 0.0f}, false});
        world.Step();
    }
    EXPECT_NEAR(world.FindPlayer(1)->pos.x, 64.9f, 0.2f);

    // 停止移动，瞄准 (1,0) 开火一枪
    world.QueueInput(1, PlayerInput{seq++, {0.0f, 0.0f}, {1.0f, 0.0f}, true});
    world.Step();
    ASSERT_EQ(world.Bullets().size(), 1u);

    // 飞行约 10~12 Tick 内命中，target HP 减 20，子弹消失
    bool hit = false;
    for (int i = 0; i < 15; ++i) {
        world.Step();
        if (world.FindPlayer(2)->hp == kPlayerHp - kBulletDamage) {
            hit = true;
            break;
        }
    }
    EXPECT_TRUE(hit);
    EXPECT_TRUE(world.Bullets().empty());
    EXPECT_FALSE(world.CheckGameOver().has_value());

    // 再按住开火直到击杀（总共 5 次命中）
    for (int i = 0; i < 60; ++i) {
        world.QueueInput(1, PlayerInput{seq++, {0.0f, 0.0f}, {1.0f, 0.0f}, true});
        world.Step();
        if (world.CheckGameOver().has_value()) {
            break;
        }
    }

    auto over = world.CheckGameOver();
    ASSERT_TRUE(over.has_value());
    EXPECT_EQ(over->winner_id, 1u);
    EXPECT_EQ(over->reason, battle::REASON_LAST_ALIVE);
    EXPECT_FALSE(world.FindPlayer(2)->alive);
    EXPECT_EQ(world.FindPlayer(2)->hp, 0);
}

TEST(BattleWorldCombatTest, SimultaneousKillResultsInDraw) {
    BattleWorld world;
    world.AddPlayer(1, "p1", 0, 2);  // (25, 50)
    world.AddPlayer(2, "p2", 1, 2);  // (75, 50)

    uint32_t s1 = 1;
    uint32_t s2 = 1;
    // 双方同时按住开火互相射击，将在同一 Tick 同时发射第 5 颗并同归于尽
    std::optional<GameOverInfo> over;
    for (int i = 0; i < 120; ++i) {
        world.QueueInput(1, PlayerInput{s1++, {0.0f, 0.0f}, {1.0f, 0.0f}, true});
        world.QueueInput(2, PlayerInput{s2++, {0.0f, 0.0f}, {-1.0f, 0.0f}, true});
        world.Step();
        over = world.CheckGameOver();
        if (over.has_value()) {
            break;
        }
    }

    ASSERT_TRUE(over.has_value());
    EXPECT_EQ(over->winner_id, 0u);
    EXPECT_EQ(over->reason, battle::REASON_DRAW);
}

TEST(BattleWorldCombatTest, RemovePlayerTriggersOpponentLeft) {
    BattleWorld world;
    world.AddPlayer(1, "p1", 0, 2);
    world.AddPlayer(2, "p2", 1, 2);
    world.Step();

    EXPECT_TRUE(world.RemovePlayer(2));
    auto over = world.CheckGameOver();
    ASSERT_TRUE(over.has_value());
    EXPECT_EQ(over->winner_id, 1u);
    EXPECT_EQ(over->reason, battle::REASON_OPPONENT_LEFT);
}

}  // namespace
}  // namespace bs
