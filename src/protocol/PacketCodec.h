#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <google/protobuf/message_lite.h>

namespace bs {

struct Packet {
    uint16_t msg_id = 0;
    std::vector<uint8_t> body;
};

using Buffer = std::vector<uint8_t>;
using BufferPtr = std::shared_ptr<const Buffer>;

/// 流式二进制帧解码器（不依赖网络库，处理 TCP 粘包与半包）。
/// 帧格式（Big-Endian）：[4B body_len][2B msg_id][body_len B payload]
class PacketDecoder {
public:
    enum class Result {
        kOk,
        kNeedMore,
        kError,
    };

    /// 将新收到的字节流追加到内部缓冲区。
    void Feed(const uint8_t* data, size_t len);

    /// 尝试从缓冲区解析出一个完整包。
    Result Next(Packet& out);

    /// 返回当前尚未消费的字节数。
    size_t Buffered() const { return buf_.size() - read_pos_; }

private:
    void Compact();

    std::vector<uint8_t> buf_;
    size_t read_pos_ = 0;
};

/// 将 Protobuf 消息编码为带 6 字节大端包头的共享缓冲区。
/// 若序列化长度超过 kMaxBodyLen 或序列化失败，返回 nullptr。
BufferPtr EncodePacket(uint16_t msg_id, const google::protobuf::MessageLite& msg);

/// 将原始字节负载编码为带 6 字节大端包头的共享缓冲区（主要用于测试）。
BufferPtr EncodeRaw(uint16_t msg_id, const uint8_t* body, size_t len);

}  // namespace bs
