#include "room/BattleRoom.h"

#include <utility>

#include <asio/post.hpp>

#include "battle.pb.h"
#include "common/Constants.h"
#include "common/Log.h"
#include "common/Metrics.h"
#include "network/Session.h"

namespace bs {

BattleRoom::BattleRoom(uint32_t room_id,
                       asio::io_context& io,
                       const std::vector<RoomPlayerInit>& players,
                       FinishCallback on_finish)
    : room_id_(room_id),
      strand_(asio::make_strand(io)),
      timer_(strand_),
      on_finish_(std::move(on_finish)) {
    const size_t total = players.size();
    for (size_t i = 0; i < total; ++i) {
        const auto& init = players[i];
        world_.AddPlayer(init.player_id, init.player_name, i, total);
        players_.emplace(init.player_id, init.session);
    }
}

void BattleRoom::Start() {
    auto self = shared_from_this();
    asio::post(strand_, [self]() {
        if (self->finished_) {
            return;
        }
        self->next_tick_time_ = std::chrono::steady_clock::now();
        self->ScheduleNextTick();
        LOG_INFO("BattleRoom " << self->room_id_ << " started with "
                 << self->players_.size() << " players");
    });
}

void BattleRoom::PushEvent(RoomEvent ev) {
    events_.Push(std::move(ev));
}

void BattleRoom::Stop() {
    auto self = shared_from_this();
    asio::post(strand_, [self]() {
        self->StopInStrand();
    });
}

void BattleRoom::ScheduleNextTick() {
    if (finished_) {
        return;
    }

    // 防漂移定时关键：基于理论时间点累加 (+50ms)，而不是 expires_after(50ms)。
    // 若单帧计算花了 2ms，下一帧仍会在原本的 50ms 时刻触发，不会越跑越慢。
    next_tick_time_ += kTickInterval;
    const auto now = std::chrono::steady_clock::now();
    if (now - next_tick_time_ > 3 * kTickInterval) {
        // 如果服务器严重卡顿落后超过 3 帧，放弃追帧并重新对齐当前时间，避免连续空转追帧
        LOG_WARN("BattleRoom " << room_id_ << " tick overrun, realigning timer");
        Metrics::Instance().OnTickOverrun();
        next_tick_time_ = now;
    }

    timer_.expires_at(next_tick_time_);
    auto self = shared_from_this();
    timer_.async_wait([self](const asio::error_code& ec) {
        if (!ec) {
            self->OnTick();
        }
    });
}

void BattleRoom::OnTick() {
    if (finished_) {
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();

    // 1. 消费过去 50ms 内积压的所有事件（一次性 O(1) 交换取出）
    auto batch = events_.SwapAll();
    for (auto& ev : batch) {
        if (auto* in_ev = std::get_if<InputEvent>(&ev)) {
            world_.QueueInput(in_ev->player_id, in_ev->input);
        } else if (auto* leave_ev = std::get_if<LeaveEvent>(&ev)) {
            if (world_.RemovePlayer(leave_ev->player_id)) {
                players_.erase(leave_ev->player_id);
                battle::S2CPlayerLeft left_msg;
                left_msg.set_player_id(leave_ev->player_id);
                if (auto buf = EncodePacket(battle::S2C_PLAYER_LEFT, left_msg)) {
                    Broadcast(buf);
                }
                LOG_INFO("BattleRoom " << room_id_ << " player "
                         << leave_ev->player_id << " left");
            }
        }
    }

    // 2. 推进一帧权威世界模拟
    world_.Step();

    // 3. 打包全量快照并共享零拷贝广播给房间内所有玩家
    const battle::S2CWorldSnapshot snap = world_.BuildSnapshot();
    if (auto buf = EncodePacket(battle::S2C_WORLD_SNAPSHOT, snap)) {
        Broadcast(buf);
    }

    // 4. 检查对局是否结束（击杀/掉线/平局 或 超过最大对局时长）
    std::optional<GameOverInfo> over = world_.CheckGameOver();
    if (!over.has_value() && world_.ServerTick() >= kMaxMatchTicks) {
        over = world_.ForceTimeoutGameOver();
    }

    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    Metrics::Instance().RecordTickUs(static_cast<uint64_t>(elapsed_us));

    if (over.has_value()) {
        finished_ = true;
        timer_.cancel();

        battle::S2CGameOver over_msg;
        over_msg.set_winner_id(over->winner_id);
        over_msg.set_reason(over->reason);
        over_msg.set_total_ticks(over->total_ticks);
        auto over_buf = EncodePacket(battle::S2C_GAME_OVER, over_msg);

        // 先对每个 Session 调用 UnbindRoom()，再发送 S2C_GAME_OVER：
        // 由于两者都是往同一个 Session strand post 任务（严格 FIFO），
        // 这样可确保客户端收到 S2C_GAME_OVER 后立刻重匹配时，服务端状态已切回 kLobby。
        for (const auto& [pid, wp] : players_) {
            (void)pid;
            if (auto session = wp.lock()) {
                session->UnbindRoom();
                if (over_buf) {
                    session->Send(over_buf);
                }
            }
        }
        players_.clear();

        LOG_INFO("BattleRoom " << room_id_ << " finished | winner=" << over->winner_id
                 << " | reason=" << static_cast<int>(over->reason)
                 << " | ticks=" << over->total_ticks);

        // 通知 RoomManager 从房间表移除本房间（延迟销毁，禁止在 OnTick 内自杀）
        if (on_finish_) {
            on_finish_(room_id_);
        }
        return;
    }

    // 5. 未结束则调度下一帧
    ScheduleNextTick();
}

void BattleRoom::Broadcast(const BufferPtr& buf) {
    for (const auto& [pid, wp] : players_) {
        (void)pid;
        if (auto session = wp.lock()) {
            session->Send(buf);
        }
    }
}

void BattleRoom::StopInStrand() {
    if (finished_) {
        return;
    }
    finished_ = true;
    timer_.cancel();

    for (const auto& [pid, wp] : players_) {
        (void)pid;
        if (auto session = wp.lock()) {
            session->UnbindRoom();
        }
    }
    players_.clear();
}

}  // namespace bs
