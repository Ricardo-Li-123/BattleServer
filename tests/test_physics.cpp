// ==============================================================================
// test_physics.cpp —— 物理工具与输入防作弊清洗测试
// ==============================================================================

#include <gtest/gtest.h>

#include <limits>

#include "battle/Physics.h"
#include "common/Constants.h"

namespace bs {
namespace {

TEST(PhysicsTest, SanitizeNormalizesOversizedMoveDir) {
    PlayerInput in;
    in.seq = 1;
    in.move_dir = {100.0f, 0.0f};
    in.aim_dir = {3.0f, 4.0f};

    ASSERT_TRUE(SanitizeInput(in, {1.0f, 0.0f}));
    EXPECT_NEAR(in.move_dir.x, 1.0f, 1e-5f);
    EXPECT_NEAR(in.move_dir.y, 0.0f, 1e-5f);
    EXPECT_NEAR(in.aim_dir.x, 0.6f, 1e-5f);
    EXPECT_NEAR(in.aim_dir.y, 0.8f, 1e-5f);
}

TEST(PhysicsTest, SanitizeRejectsNaNAndInf) {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    PlayerInput nan_move;
    nan_move.move_dir = {qnan, 0.0f};
    nan_move.aim_dir = {1.0f, 0.0f};
    EXPECT_FALSE(SanitizeInput(nan_move, {1.0f, 0.0f}));

    PlayerInput inf_aim;
    inf_aim.move_dir = {0.0f, 0.0f};
    inf_aim.aim_dir = {0.0f, inf};
    EXPECT_FALSE(SanitizeInput(inf_aim, {1.0f, 0.0f}));
}

TEST(PhysicsTest, SanitizeZeroAimUsesFallback) {
    PlayerInput in;
    in.move_dir = {0.5f, 0.0f};  // 模长 < 1，应保持原样（支持摇杆半推）
    in.aim_dir = {0.0f, 0.0f};

    ASSERT_TRUE(SanitizeInput(in, {0.0f, -2.0f}));
    EXPECT_FLOAT_EQ(in.move_dir.x, 0.5f);
    EXPECT_NEAR(in.aim_dir.x, 0.0f, 1e-5f);
    EXPECT_NEAR(in.aim_dir.y, -1.0f, 1e-5f);
}

TEST(PhysicsTest, ClampToMapRespectsRadius) {
    const Vec2 p1 = ClampToMap({-5.0f, 200.0f}, kPlayerRadius);
    EXPECT_FLOAT_EQ(p1.x, kPlayerRadius);
    EXPECT_FLOAT_EQ(p1.y, kMapH - kPlayerRadius);

    const Vec2 p2 = ClampToMap({50.0f, 50.0f}, kPlayerRadius);
    EXPECT_FLOAT_EQ(p2.x, 50.0f);
    EXPECT_FLOAT_EQ(p2.y, 50.0f);
}

TEST(PhysicsTest, CircleIntersection) {
    EXPECT_TRUE(CircleIntersect({0.0f, 0.0f}, 0.5f, {0.6f, 0.0f}, 0.15f));
    EXPECT_FALSE(CircleIntersect({0.0f, 0.0f}, 0.5f, {0.7f, 0.0f}, 0.15f));
}

}  // namespace
}  // namespace bs
