#include "room/RoomManager.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <asio/post.hpp>

#include "battle.pb.h"
#include "common/Constants.h"
#include "common/Log.h"
#include "common/Metrics.h"
#include "network/Session.h"
#include "protocol/PacketCodec.h"
#include "room/BattleRoom.h"

namespace bs {

RoomManager::RoomManager(asio::io_context& io)
    : io_(io), strand_(asio::make_strand(io)) {}

void RoomManager::JoinMatch(std::shared_ptr<Session> session, std::string player_name) {
    if (!session) {
        return;
    }
    asio::post(strand_, [this, session = std::move(session),
                         name = std::move(player_name)]() mutable {
        const uint32_t sid = session->Id();
        // 去重：若已经在队列里则不重复插入
        for (const auto& entry : match_queue_) {
            if (entry.session_id == sid) {
                battle::S2CError err;
                err.set_code(battle::ERR_ALREADY_MATCHING);
                err.set_message("Already in match queue");
                if (auto buf = EncodePacket(battle::S2C_ERROR, err)) {
                    session->Send(std::move(buf));
                }
                return;
            }
        }

        match_queue_.push_back(MatchEntry{sid, std::move(name), session});
        LOG_INFO("Session " << sid << " joined match queue (queue_size="
                 << match_queue_.size() << ")");
        TryCreateRooms();
    });
}

void RoomManager::CancelMatch(uint32_t session_id) {
    asio::post(strand_, [this, session_id]() {
        for (auto it = match_queue_.begin(); it != match_queue_.end(); ++it) {
            if (it->session_id == session_id) {
                if (auto s = it->session.lock()) {
                    s->UnbindRoom();  // 将 Session 状态切回 kLobby
                }
                match_queue_.erase(it);
                LOG_INFO("Session " << session_id << " cancelled match");
                return;
            }
        }
        // 若未在队列中（可能刚匹配成功），按设计约定静默忽略
    });
}

void RoomManager::OnSessionClosed(uint32_t session_id) {
    asio::post(strand_, [this, session_id]() {
        RemoveFromQueue(session_id);
    });
}

void RoomManager::OnRoomFinished(uint32_t room_id) {
    asio::post(strand_, [this, room_id]() {
        if (rooms_.erase(room_id) > 0) {
            Metrics::Instance().OnRoomFinished();
            LOG_INFO("RoomManager removed finished room " << room_id);
        }
    });
}

void RoomManager::StopAll() {
    asio::post(strand_, [this]() {
        match_queue_.clear();
        for (auto& [rid, room] : rooms_) {
            (void)rid;
            room->Stop();
        }
        rooms_.clear();
    });
}

void RoomManager::RemoveFromQueue(uint32_t session_id) {
    match_queue_.erase(
        std::remove_if(match_queue_.begin(), match_queue_.end(),
                       [session_id](const MatchEntry& e) {
                           return e.session_id == session_id;
                       }),
        match_queue_.end());
}

void RoomManager::TryCreateRooms() {
    while (true) {
        // 清理队头已经失效（已断开）的条目
        while (!match_queue_.empty()) {
            auto s = match_queue_.front().session.lock();
            if (!s) {
                match_queue_.pop_front();
            } else {
                break;
            }
        }

        if (match_queue_.size() < kPlayersPerRoom) {
            break;
        }

        // 取出 kPlayersPerRoom 个有效在线玩家
        std::vector<std::shared_ptr<Session>> picked_sessions;
        std::vector<RoomPlayerInit> inits;
        picked_sessions.reserve(kPlayersPerRoom);
        inits.reserve(kPlayersPerRoom);

        while (inits.size() < kPlayersPerRoom && !match_queue_.empty()) {
            MatchEntry entry = std::move(match_queue_.front());
            match_queue_.pop_front();
            if (auto s = entry.session.lock()) {
                picked_sessions.push_back(s);
                inits.push_back(RoomPlayerInit{
                    entry.session_id,
                    std::move(entry.player_name),
                    s,
                });
            }
        }

        // 如果中途有人失效导致不足 kPlayersPerRoom，把已取出的放回队头等待下次
        if (inits.size() < kPlayersPerRoom) {
            for (auto it = inits.rbegin(); it != inits.rend(); ++it) {
                match_queue_.push_front(MatchEntry{
                    it->player_id,
                    std::move(it->player_name),
                    it->session,
                });
            }
            break;
        }

        // 检查并发房间数上限
        if (rooms_.size() >= kMaxRooms) {
            battle::S2CError err;
            err.set_code(battle::ERR_SERVER_BUSY);
            err.set_message("Server room limit reached");
            auto err_buf = EncodePacket(battle::S2C_ERROR, err);
            for (const auto& s : picked_sessions) {
                if (err_buf) {
                    s->Send(err_buf);
                }
                s->UnbindRoom();
            }
            continue;
        }

        const uint32_t room_id = next_room_id_++;
        auto room = std::make_shared<BattleRoom>(
            room_id, io_, inits,
            [this](uint32_t finished_id) { OnRoomFinished(finished_id); });
        rooms_.emplace(room_id, room);
        Metrics::Instance().OnRoomCreated();

        // 先构建所有玩家的共享基础信息，再分别设置 your_player_id 下发 S2C_MATCH_SUCCESS
        battle::S2CMatchSuccess base_msg;
        base_msg.set_room_id(room_id);
        base_msg.set_tick_rate(kTickRate);
        base_msg.mutable_map_size()->set_x(kMapW);
        base_msg.mutable_map_size()->set_y(kMapH);

        for (const auto& init : inits) {
            const PlayerEntity* pe = room->World().FindPlayer(init.player_id);
            auto* pi = base_msg.add_players();
            pi->set_player_id(init.player_id);
            pi->set_player_name(init.player_name);
            if (pe != nullptr) {
                pi->mutable_spawn_pos()->set_x(pe->pos.x);
                pi->mutable_spawn_pos()->set_y(pe->pos.y);
            }
        }

        for (const auto& s : picked_sessions) {
            s->BindRoom(room);
            base_msg.set_your_player_id(s->Id());
            if (auto buf = EncodePacket(battle::S2C_MATCH_SUCCESS, base_msg)) {
                s->Send(std::move(buf));
            }
        }

        room->Start();
    }
}

}  // namespace bs
