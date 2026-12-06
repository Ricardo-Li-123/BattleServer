#pragma once

// ==============================================================================
// Entity.h —— 战斗核心数据结构（纯值类型，不依赖网络与线程）
//
// 初学者导读：
//   游戏服务器架构中，最核心的原则之一是“逻辑与网络解耦”：
//   Entity.h / Physics / BattleWorld 只关心坐标、速度、血量、输入缓冲等数学状态，
//   完全不知道 Socket、Asio、Session 的存在。
//   这样做的好处：不用启动网络就能直接写单元测试毫秒级验证移动和碰撞逻辑！
// ==============================================================================

#include <cstdint>
#include <deque>
#include <string>

#include "common/Constants.h"

namespace bs {

/// 二维平面向量（纯 C++ POD 结构，避免在战斗循环里频繁构造 Protobuf 对象）
struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

/// 清洗后的玩家单帧输入指令
struct PlayerInput {
    uint32_t seq = 0;
    Vec2 move_dir{};
    Vec2 aim_dir{1.0f, 0.0f};
    bool is_fire = false;
};

/// 玩家战斗实体
struct PlayerEntity {
    uint32_t player_id = 0;
    std::string player_name;
    Vec2 pos{};
    Vec2 aim_dir{1.0f, 0.0f};
    Vec2 last_move_dir{};               // 当输入缓冲暂时为空时，沿用上一帧移动方向
    int32_t hp = kPlayerHp;
    bool alive = true;
    uint32_t fire_cd_ticks = 0;         // 剩余射击冷却帧数（0 表示可以开火）
    uint32_t last_received_seq = 0;     // 已接收的最高输入序号（防重复/乱序包）
    uint32_t last_processed_seq = 0;    // 已在 Step() 中实际消费的最新输入序号（下发给客户端做回滚）
    std::deque<PlayerInput> input_buffer;
};

/// 子弹战斗实体（将在 Phase 4 接入发射与碰撞）
struct BulletEntity {
    uint32_t bullet_id = 0;
    uint32_t owner_id = 0;
    Vec2 pos{};
    Vec2 vel{};
    uint32_t ttl_ticks = kBulletTtlTicks;
    bool dead = false;
};

}  // namespace bs
