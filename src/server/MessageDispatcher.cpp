#include "server/MessageDispatcher.h"

#include "battle.pb.h"
#include "common/Log.h"
#include "common/Metrics.h"
#include "common/Time.h"
#include "network/Session.h"

namespace bs {

void MessageDispatcher::Dispatch(const std::shared_ptr<Session>& session, const Packet& pkt) {
    switch (pkt.msg_id) {
        case battle::C2S_HEARTBEAT:
            HandleHeartbeat(session, pkt);
            break;

        default:
            // 未知消息号只记日志并丢弃，不断开连接，方便以后协议向后兼容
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

}  // namespace bs
