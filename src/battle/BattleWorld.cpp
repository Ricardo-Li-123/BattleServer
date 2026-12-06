#include "battle/BattleWorld.h"

#include <cmath>
#include <utility>

#include "battle/Physics.h"
#include "common/Constants.h"

namespace bs {

namespace {

constexpr float kPi = 3.14159265358979323846f;

}  // namespace

const PlayerEntity& BattleWorld::AddPlayer(uint32_t player_id,
                                           std::string player_name,
                                           size_t spawn_index,
                                           size_t total_players) {
    const Vec2 center{kMapW * 0.5f, kMapH * 0.5f};
    const size_t n = (total_players > 0) ? total_players : 1;
    // 从左半边 (pi) 开始均匀分布在半径 kSpawnRadius 的圆周上：2 人时为 (25,50) 与 (75,50)
    const float angle =
        kPi + (2.0f * kPi * static_cast<float>(spawn_index)) / static_cast<float>(n);

    Vec2 spawn_pos{
        center.x + kSpawnRadius * std::cos(angle),
        center.y + kSpawnRadius * std::sin(angle),
    };
    spawn_pos = ClampToMap(spawn_pos, kPlayerRadius);

    PlayerEntity entity;
    entity.player_id = player_id;
    entity.player_name = std::move(player_name);
    entity.pos = spawn_pos;
    entity.aim_dir = Normalize(center - spawn_pos);

    auto [it, inserted] = players_.emplace(player_id, std::move(entity));
    if (!inserted) {
        it->second = entity;
    }
    return it->second;
}

bool BattleWorld::RemovePlayer(uint32_t player_id) {
    return players_.erase(player_id) > 0;
}

void BattleWorld::QueueInput(uint32_t player_id, PlayerInput input) {
    auto it = players_.find(player_id);
    if (it == players_.end() || !it->second.alive) {
        return;
    }

    PlayerEntity& p = it->second;
    // 丢弃重复或乱序的旧序号输入（客户端输入序号必须严格递增，从 1 开始）
    if (input.seq <= p.last_received_seq) {
        return;
    }

    const Vec2 fallback_aim =
        p.input_buffer.empty() ? p.aim_dir : p.input_buffer.back().aim_dir;
    if (!SanitizeInput(input, fallback_aim)) {
        return;  // 非法 NaN/Inf 输入直接丢弃
    }

    p.last_received_seq = input.seq;
    p.input_buffer.push_back(input);

    // 限制输入缓冲最大长度：防止客户端一次性囤积大量输入造成操作延迟飙升
    while (p.input_buffer.size() > kInputBufferMax) {
        p.input_buffer.pop_front();
    }
}

void BattleWorld::Step() {
    // 1. 每名存活玩家每 Tick 恰好消费 1 条输入（保证 1 条输入 = 1 个 50ms 物理步长）
    for (auto& [pid, p] : players_) {
        (void)pid;
        if (!p.alive) {
            continue;
        }

        if (!p.input_buffer.empty()) {
            const PlayerInput cmd = p.input_buffer.front();
            p.input_buffer.pop_front();
            p.last_move_dir = cmd.move_dir;
            p.aim_dir = cmd.aim_dir;
            p.last_processed_seq = cmd.seq;
        }
        // 若缓冲暂时为空，则沿用 p.last_move_dir 与 p.aim_dir，last_processed_seq 保持不变

        // 2. 物理移动步进并钳制到地图边界内
        const Vec2 delta = p.last_move_dir * (kPlayerSpeed * kDt);
        p.pos = ClampToMap(p.pos + delta, kPlayerRadius);
    }

    ++server_tick_;
}

battle::S2CWorldSnapshot BattleWorld::BuildSnapshot() const {
    battle::S2CWorldSnapshot snap;
    snap.set_server_tick(server_tick_);

    for (const auto& [pid, p] : players_) {
        (void)pid;
        auto* ps = snap.add_players();
        ps->set_player_id(p.player_id);
        ps->mutable_pos()->set_x(p.pos.x);
        ps->mutable_pos()->set_y(p.pos.y);
        ps->mutable_aim_dir()->set_x(p.aim_dir.x);
        ps->mutable_aim_dir()->set_y(p.aim_dir.y);
        ps->set_hp(p.hp);
        ps->set_alive(p.alive);
        ps->set_last_processed_seq(p.last_processed_seq);
    }

    for (const auto& b : bullets_) {
        auto* bs_proto = snap.add_bullets();
        bs_proto->set_bullet_id(b.bullet_id);
        bs_proto->set_owner_id(b.owner_id);
        bs_proto->mutable_pos()->set_x(b.pos.x);
        bs_proto->mutable_pos()->set_y(b.pos.y);
        bs_proto->mutable_vel()->set_x(b.vel.x);
        bs_proto->mutable_vel()->set_y(b.vel.y);
    }

    return snap;
}

const PlayerEntity* BattleWorld::FindPlayer(uint32_t player_id) const {
    auto it = players_.find(player_id);
    return (it != players_.end()) ? &it->second : nullptr;
}

}  // namespace bs
