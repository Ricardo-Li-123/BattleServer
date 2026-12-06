#pragma once

// ==============================================================================
// MessageDispatcher.h —— 业务消息路由器
//
// 初学者导读：
//   网络层（Session）只负责把 TCP 字节流拆成一个个带 msg_id 的 Packet，
//   MessageDispatcher 根据 Packet.msg_id 和 Session 当前状态（大厅/匹配中/战斗中）
//   校验合法性，再把请求转发给 RoomManager 或 BattleRoom。
// ==============================================================================

#include <memory>

#include "protocol/PacketCodec.h"

namespace bs {

class RoomManager;
class Session;

class MessageDispatcher {
public:
    explicit MessageDispatcher(RoomManager* room_manager = nullptr)
        : room_manager_(room_manager) {}

    /// 在 Session 的 strand 上被调用，处理解码后的单个完整数据包
    void Dispatch(const std::shared_ptr<Session>& session, const Packet& pkt);

private:
    void HandleHeartbeat(const std::shared_ptr<Session>& session, const Packet& pkt);
    void HandleJoinMatch(const std::shared_ptr<Session>& session, const Packet& pkt);
    void HandleCancelMatch(const std::shared_ptr<Session>& session, const Packet& pkt);
    void HandlePlayerInput(const std::shared_ptr<Session>& session, const Packet& pkt);

    RoomManager* room_manager_ = nullptr;
};

}  // namespace bs
