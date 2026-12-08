#pragma once

// ==============================================================================
// BattleWorld.h —— 权威战斗世界模拟（纯逻辑，确定性驱动）
//
// 初学者导读：
//   BattleWorld 负责单局战斗内所有实体的完整生命周期：
//   1. 消费玩家输入（1 Tick = 1 条输入）、更新移动与朝向、处理开火冷却与生成子弹
//   2. 推进玩家与子弹位置，处理子弹 TTL 超时与出界销毁
//   3. 圆形碰撞检测、扣血、阵亡判定
//   4. 胜负结算判定（击杀、对手掉线、平局、超时）
//   5. 打包 S2CWorldSnapshot
// ==============================================================================

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "battle.pb.h"
#include "battle/Entity.h"
#include "common/ObjectPool.h"

namespace bs {

struct GameOverInfo {
    uint32_t winner_id = 0;  // 0 表示平局 / 无唯一胜者
    battle::GameOverReason reason = battle::REASON_NONE;
    uint64_t total_ticks = 0;
};

class BattleWorld {
public:
    BattleWorld() = default;
    ~BattleWorld();

    BattleWorld(const BattleWorld&) = delete;
    BattleWorld& operator=(const BattleWorld&) = delete;
    /// 按玩家序号在地图中心圆周上均匀分配出生点，并初始化朝向地图中心
    const PlayerEntity& AddPlayer(uint32_t player_id,
                                  std::string player_name,
                                  size_t spawn_index,
                                  size_t total_players);

    /// 移除离开/掉线的玩家
    bool RemovePlayer(uint32_t player_id);

    /// 将来自网络层的玩家输入校验后放入该玩家的待消费队列
    void QueueInput(uint32_t player_id, PlayerInput input);

    /// 推进一个固定帧（50ms）：消费输入 -> 开火 -> 移动 -> 子弹碰撞 -> 阵亡
    void Step();

    /// 检查是否达到正常结束条件（仅剩 1 人存活、无人存活平局、对手全退）
    std::optional<GameOverInfo> CheckGameOver() const;

    /// 达到最大对局时长时，按剩余血量裁决胜负（血量最高者胜，同血量则平局）
    GameOverInfo ForceTimeoutGameOver() const;

    /// 将当前世界所有玩家与子弹状态打包为 Protobuf 快照消息
    battle::S2CWorldSnapshot BuildSnapshot() const;

    const PlayerEntity* FindPlayer(uint32_t player_id) const;
    size_t PlayerCount() const { return players_.size(); }
    const std::vector<BulletEntity*>& Bullets() const { return bullets_; }
    uint64_t ServerTick() const { return server_tick_; }

private:
    uint64_t server_tick_ = 0;
    uint32_t next_bullet_id_ = 1;
    size_t initial_player_count_ = 0;
    bool had_player_left_ = false;

    // 使用有序 map 按 player_id 升序存储，保证每次遍历和快照输出顺序完全确定
    std::map<uint32_t, PlayerEntity> players_;
    // 子弹实体从专属对象池借用，避免高频 new/delete 与大结构体搬移
    ObjectPool<BulletEntity, 64> bullet_pool_;
    std::vector<BulletEntity*> bullets_;
};

}  // namespace bs
