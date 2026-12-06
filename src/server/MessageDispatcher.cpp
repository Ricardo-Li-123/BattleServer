#include "server/MessageDispatcher.h"

#include <string>

#include "battle.pb.h"
#include "battle/Entity.h"
#include "common/Log.h"
#include "common/Metrics.h"
#include "common/Time.h"
#include "network/Session.h"
#include "room/BattleRoom.h"
#include "room/RoomEvent.h"
#include "room/RoomManager.h"

namespace bs {

namespace {

void SendError(const std::shared_ptr<Session>& session,
               battle::ErrorCode code,
               const std::string& msg) {
    battle::S2CError err;
    err.set_code(code);
    err.set_message(msg);
    if (auto buf = EncodePacket(battle::S2C_ERROR, err)) {
        session->Send(std::move(buf));
    }
}

}  // namespace

void MessageDispatcher::Dispatch(const std::shared_ptr<Session>& session, const Packet& pkt) {
    switch (pkt.msg_id) {
        case battle::C2S_HEARTBEAT:
            HandleHeartbeat(session, pkt);
            break;
        case battle::C2S_JOIN_MATCH:
            HandleJoinMatch(session, pkt);
            break;
        case battle::C2S_CANCEL_MATCH:
            HandleCancelMatch(session, pkt);
            break;
        case battle::C2S_PLAYER_INPUT:
            HandlePlayerInput(session, pkt);
            break;
        default:
            LOG_WARN("Session " << session->Id()
                     << " sent unknown/unhandled msg_id=" << pkt.msg_id);
            break;
    }
}

void MessageDispatcher::HandleHeartbeat(const std::shared_ptr<Session>& session,
                                        const Packet& pkt) {
    battle::C2SHeartbeat req;
    if (!req.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
        LOG_WARN("Session " << session->Id() << " invalid C2SHeartbeat payload");
        session->Close(CloseReason::kProtocolError);
        return;
    }

    battle::S2CHeartbeat resp;
    resp.set_client_time_ms(req.client_time_ms());
    resp.set_server_time_ms(NowUnixMs());

    if (auto buf = EncodePacket(battle::S2C_HEARTBEAT, resp)) {
        session->Send(std::move(buf));
    }
}

void MessageDispatcher::HandleJoinMatch(const std::shared_ptr<Session>& session,
                                        const Packet& pkt) {
    battle::C2SJoinMatch req;
    if (!req.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
        LOG_WARN("Session " << session->Id() << " invalid C2SJoinMatch payload");
        session->Close(CloseReason::kProtocolError);
        return;
    }

    const auto state = session->GetState();
    if (state == Session::State::kMatching) {
        SendError(session, battle::ERR_ALREADY_MATCHING, "Already in match queue");
        return;
    }
    if (state != Session::State::kLobby) {
        SendError(session, battle::ERR_INVALID_STATE, "Cannot join match in current state");
        return;
    }

    if (room_manager_ == nullptr) {
        SendError(session, battle::ERR_SERVER_BUSY, "Matchmaking unavailable");
        return;
    }

    session->SetState(Session::State::kMatching);
    std::string name = req.player_name();
    if (name.empty()) {
        name = "Player" + std::to_string(session->Id());
    }
    room_manager_->JoinMatch(session, std::move(name));
}

void MessageDispatcher::HandleCancelMatch(const std::shared_ptr<Session>& session,
                                          const Packet& pkt) {
    battle::C2SCancelMatch req;
    if (!req.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
        LOG_WARN("Session " << session->Id() << " invalid C2SCancelMatch payload");
        session->Close(CloseReason::kProtocolError);
        return;
    }

    // 仅在 Matching 状态允许取消；其他状态（如刚匹配进房）静默忽略
    if (session->GetState() != Session::State::kMatching || room_manager_ == nullptr) {
        return;
    }
    room_manager_->CancelMatch(session->Id());
}

void MessageDispatcher::HandlePlayerInput(const std::shared_ptr<Session>& session,
                                          const Packet& pkt) {
    battle::C2SPlayerInput req;
    if (!req.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
        LOG_WARN("Session " << session->Id() << " invalid C2SPlayerInput payload");
        session->Close(CloseReason::kProtocolError);
        return;
    }

    // 非战斗中发来的输入直接静默丢弃（常见于对局刚结束时在途的延迟包）
    if (session->GetState() != Session::State::kInBattle) {
        return;
    }

    if (auto room = session->GetRoom().lock()) {
        PlayerInput input;
        input.seq = req.seq();
        input.move_dir = {req.move_dir().x(), req.move_dir().y()};
        input.aim_dir = {req.aim_dir().x(), req.aim_dir().y()};
        input.is_fire = req.is_fire();
        room->PushEvent(InputEvent{session->Id(), input});
    }
}

}  // namespace bs
