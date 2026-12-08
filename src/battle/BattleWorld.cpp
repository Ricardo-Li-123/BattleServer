#include "battle/BattleWorld.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "battle/Physics.h"
#include "common/Constants.h"

namespace bs {

namespace {

constexpr float kPi = 3.14159265358979323846f;

}  // namespace

BattleWorld::~BattleWorld() {
    // 析构前把所有在场子弹归还给对象池，满足 ObjectPool 零泄漏检查
    for (BulletEntity* b : bullets_) {
        bullet_pool_.Release(b);
    }
    bullets_.clear();
}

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
    initial_player_count_ = std::max(initial_player_count_, players_.size());
    return it->second;
}

bool BattleWorld::RemovePlayer(uint32_t player_id) {
    if (players_.erase(player_id) > 0) {
        had_player_left_ = true;
        return true;
    }
    return false;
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
    // -------------------- 阶段 1：消费输入 + 射击冷却 + 生成子弹 --------------------
    for (auto& [pid, p] : players_) {
        (void)pid;
        if (!p.alive) {
            continue;
        }

        if (p.fire_cd_ticks > 0) {
            --p.fire_cd_ticks;
        }

        bool is_fire = false;
        if (!p.input_buffer.empty()) {
            const PlayerInput cmd = p.input_buffer.front();
            p.input_buffer.pop_front();
            p.last_move_dir = cmd.move_dir;
            p.aim_dir = cmd.aim_dir;
            p.last_processed_seq = cmd.seq;
            is_fire = cmd.is_fire;
        }
        // 若缓冲暂时为空，则沿用 p.last_move_dir 与 p.aim_dir，但禁止自动开火

        if (is_fire && p.fire_cd_ticks == 0) {
            BulletEntity* bullet = bullet_pool_.Acquire();
            bullet->bullet_id = next_bullet_id_++;
            bullet->owner_id = p.player_id;
            // 在玩家碰撞圆边缘外侧生成子弹，视觉更自然
            bullet->pos = p.pos + p.aim_dir * (kPlayerRadius + kBulletRadius);
            bullet->vel = p.aim_dir * kBulletSpeed;
            bullet->ttl_ticks = kBulletTtlTicks;
            bullet->dead = false;
            bullets_.push_back(bullet);

            p.fire_cd_ticks = kFireCooldownTicks;
        }
    }

    // -------------------- 阶段 2：玩家移动步进与边界钳制 --------------------
    for (auto& [pid, p] : players_) {
        (void)pid;
        if (!p.alive) {
            continue;
        }
        const Vec2 delta = p.last_move_dir * (kPlayerSpeed * kDt);
        p.pos = ClampToMap(p.pos + delta, kPlayerRadius);
    }

    // -------------------- 阶段 3：子弹飞行步进、TTL 与出界检查 --------------------
    for (BulletEntity* b : bullets_) {
        b->pos = b->pos + b->vel * kDt;
        if (b->ttl_ticks > 0) {
            --b->ttl_ticks;
        }
        const bool out_of_bounds =
            (b->pos.x < 0.0f || b->pos.x > kMapW || b->pos.y < 0.0f || b->pos.y > kMapH);
        if (b->ttl_ticks == 0 || out_of_bounds) {
            b->dead = true;
        }
    }

    // -------------------- 阶段 4：圆形碰撞检测与伤害扣减 --------------------
    for (BulletEntity* b : bullets_) {
        if (b->dead) {
            continue;
        }
        for (auto& [pid, p] : players_) {
            (void)pid;
            // 跳过已阵亡玩家与子弹发射者本人（防止刚射出就击中自己）
            if (!p.alive || b->owner_id == p.player_id) {
                continue;
            }
            if (CircleIntersect(b->pos, kBulletRadius, p.pos, kPlayerRadius)) {
                p.hp -= kBulletDamage;
                b->dead = true;  // 一颗子弹只能命中一名目标
                break;
            }
        }
    }

    // -------------------- 阶段 5：阵亡标记与回收失效子弹到对象池 --------------------
    for (auto& [pid, p] : players_) {
        (void)pid;
        if (p.alive && p.hp <= 0) {
            p.hp = 0;
            p.alive = false;
        }
    }

    // 双指针原地紧凑前移，既保持子弹列表顺序确定，又把失效子弹归还对象池复用
    size_t write_idx = 0;
    for (size_t i = 0; i < bullets_.size(); ++i) {
        if (bullets_[i]->dead) {
            bullet_pool_.Release(bullets_[i]);
        } else {
            bullets_[write_idx++] = bullets_[i];
        }
    }
    bullets_.resize(write_idx);

    ++server_tick_;
}

std::optional<GameOverInfo> BattleWorld::CheckGameOver() const {
    // 单人测试场景不自动判结束，除非曾经有至少 2 名玩家或发生过玩家离开
    if (initial_player_count_ < 2 && !had_player_left_) {
        return std::nullopt;
    }

    size_t alive_count = 0;
    uint32_t last_alive_id = 0;
    for (const auto& [pid, p] : players_) {
        if (p.alive) {
            ++alive_count;
            last_alive_id = pid;
        }
    }

    if (alive_count == 0) {
        return GameOverInfo{0, battle::REASON_DRAW, server_tick_};
    }
    if (alive_count == 1) {
        const auto reason = (players_.size() <= 1 && had_player_left_)
                                ? battle::REASON_OPPONENT_LEFT
                                : battle::REASON_LAST_ALIVE;
        return GameOverInfo{last_alive_id, reason, server_tick_};
    }
    return std::nullopt;
}

GameOverInfo BattleWorld::ForceTimeoutGameOver() const {
    int32_t best_hp = -1;
    uint32_t winner_id = 0;
    bool tie = false;

    for (const auto& [pid, p] : players_) {
        if (!p.alive) {
            continue;
        }
        if (p.hp > best_hp) {
            best_hp = p.hp;
            winner_id = pid;
            tie = false;
        } else if (p.hp == best_hp) {
            tie = true;
        }
    }

    return GameOverInfo{tie ? 0u : winner_id, battle::REASON_TIMEOUT, server_tick_};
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

    for (const BulletEntity* b : bullets_) {
        auto* bs_proto = snap.add_bullets();
        bs_proto->set_bullet_id(b->bullet_id);
        bs_proto->set_owner_id(b->owner_id);
        bs_proto->mutable_pos()->set_x(b->pos.x);
        bs_proto->mutable_pos()->set_y(b->pos.y);
        bs_proto->mutable_vel()->set_x(b->vel.x);
        bs_proto->mutable_vel()->set_y(b->vel.y);
    }

    return snap;
}

const PlayerEntity* BattleWorld::FindPlayer(uint32_t player_id) const {
    auto it = players_.find(player_id);
    return (it != players_.end()) ? &it->second : nullptr;
}

}  // namespace bs
