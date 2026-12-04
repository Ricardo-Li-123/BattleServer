#pragma once

// ==============================================================================
// MessageDispatcher.h —— 业务消息路由器
//
// 初学者导读：
//   网络层（Session）只负责把 TCP 字节流拆成一个个带 msg_id 的 Packet，
//   但它不应该知道“什么是心跳、什么是匹配、什么是开火”。
//   MessageDispatcher 就是连接“网络层”和“业务层”的桥梁：
//   它根据 Packet.msg_id 找到对应的处理函数，反序列化 Protobuf，检查 Session
//   当前状态是否合法，再交给对应业务模块处理。
// ==============================================================================

#include <memory>

#include "protocol/PacketCodec.h"

namespace bs {

class Session;

class MessageDispatcher {
public:
    /// 在 Session 的 strand 上被调用，处理解码后的单个完整数据包
    void Dispatch(const std::shared_ptr<Session>& session, const Packet& pkt);

private:
    void HandleHeartbeat(const std::shared_ptr<Session>& session, const Packet& pkt);
};

}  // namespace bs
