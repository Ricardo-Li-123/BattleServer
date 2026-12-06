#pragma once

// ==============================================================================
// BattleWorld.h —— 权威战斗世界模拟（纯逻辑，确定性驱动）
//
// 初学者导读：
//   BattleWorld 负责单局战斗内所有实体的状态演化，每 50ms 被 BattleRoom::OnTick
//   调用一次 Step()。
//   本阶段（Phase 3）实现了：玩家出生点分配、输入队列防抖与限流、每 Tick 恰好消费
//   1 条输入的确定性移动模拟，以及生成 S2CWorldSnapshot。
//   在 Phase 4 中会继续补全：开火冷却、子弹步进、圆形碰撞伤害及胜负判定。
// ==============================================================================

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "battle.pb.h"
#include "battle/Entity.h"

namespace bs {

class BattleWorld {
public:
    /// 按玩家序号在地图中心圆周上均匀分配出生点，并初始化朝向地图中心
    const PlayerEntity& AddPlayer(uint32_t player_id,
                                  std::string player_name,
                                  size_t spawn_index,
                                  size_t total_players);

    /// 移除离开/掉线的玩家
    bool RemovePlayer(uint32_t player_id);

    /// 将来自网络层的玩家输入校验后放入该玩家的待消费队列
    void QueueInput(uint32_t player_id, PlayerInput input);

    /// 推进一个固定帧（50ms）：每个玩家恰好消费 1 条输入并更新位置
    void Step();

    /// 将当前世界所有玩家与子弹状态打包为 Protobuf 快照消息
    battle::S2CWorldSnapshot BuildSnapshot() const;

    const PlayerEntity* FindPlayer(uint32_t player_id) const;
    size_t PlayerCount() const { return players_.size(); }
    uint64_t ServerTick() const { return server_tick_; }

private:
    uint64_t server_tick_ = 0;
    // 使用有序 map 按 player_id 升序存储，保证每次遍历和快照输出顺序完全确定
    std::map<uint32_t, PlayerEntity> players_;
    std::vector<BulletEntity> bullets_;
};

}  // namespace bs
