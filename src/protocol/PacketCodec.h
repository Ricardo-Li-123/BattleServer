#pragma once

// ==============================================================================
// PacketCodec.h —— TCP 二进制协议帧编解码器
//
// 初学者导读：为什么需要 PacketCodec？
//   TCP 是“字节流”协议，没有“消息边界”的概念。假设客户端连续发送了两个数据包 A 和 B，
//   服务端调用一次 async_read_some 收到的可能是：
//     - 粘包：A 和 B 粘在一起（甚至 A + B + C 的前一半）
//     - 半包：只收到了 A 的前 3 个字节，剩下的数据还在网络传输中
//
//   解决办法是在每个 Protobuf 消息前面加上一个“定长包头”，约定如下帧格式：
//     +------------------+-----------------+------------------------+
//     | body_len (4 字节) | msg_id (2 字节) | body (body_len 字节)    |
//     +------------------+-----------------+------------------------+
//     |<-------- 固定 6 字节包头 ----------->|<----- 变长 Protobuf --->|
//
//   所有整数统一采用网络字节序（Big-Endian，大端序：高位字节在低地址）。
//   收包流程：Socket 收到字节 -> Feed() 塞进缓冲区 -> 循环调用 Next() 拆出一个个完整包。
// ==============================================================================

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <google/protobuf/message_lite.h>

namespace bs {

/// 解码后的单个完整数据包（已剥离 6 字节包头）
struct Packet {
    uint16_t msg_id = 0;         // 消息号（对应 battle::MsgID）
    std::vector<uint8_t> body;   // Protobuf 序列化后的原始二进制负载
};

// 发送缓冲区使用 shared_ptr<const Buffer>：
// 房间广播世界快照时，只需调用一次 EncodePacket() 生成一份不可变缓冲区，
// 然后把同一个 BufferPtr 传给所有玩家的 Session::Send()，避免为每个玩家重复拷贝和序列化。
using Buffer = std::vector<uint8_t>;
using BufferPtr = std::shared_ptr<const Buffer>;

/// 流式二进制帧解码器（纯内存状态机，不依赖 Asio，便于独立单元测试）。
/// 每个客户端连接（Session）各自持有一个 PacketDecoder 实例。
class PacketDecoder {
public:
    enum class Result {
        kOk,        // 成功拆出一个完整包，已写入 out，可继续调用 Next() 看缓冲区是否还有粘包
        kNeedMore,  // 数据不够一个完整包（半包或空），等待下次网络读取再 Feed()
        kError,     // 协议格式非法（例如 body_len 超过 kMaxBodyLen），调用方应断开连接
    };

    /// 将网络层新读取到的字节追加到内部接收缓冲区尾部。
    void Feed(const uint8_t* data, size_t len);

    /// 尝试从内部缓冲区头部解析出一个完整数据包。
    Result Next(Packet& out);

    /// 返回当前缓冲区中尚未被消费的字节数。
    size_t Buffered() const { return buf_.size() - read_pos_; }

private:
    /// 当已读偏移超过缓冲区一半时，将剩余未读数据前移，防止 buf_ 无限增长。
    void Compact();

    std::vector<uint8_t> buf_;  // 接收字节缓冲区
    size_t read_pos_ = 0;       // 当前待读取位置游标（[0, read_pos_) 为已消费的旧数据）
};

/// 【编码】将 Protobuf 消息打包成 [4B body_len][2B msg_id][body] 格式的共享缓冲区。
/// 若消息序列化长度超过 kMaxBodyLen 或序列化失败，返回 nullptr。
BufferPtr EncodePacket(uint16_t msg_id, const google::protobuf::MessageLite& msg);

/// 【编码】将任意原始字节打包成带 6 字节包头的共享缓冲区（主要用于单元测试或空包体）。
BufferPtr EncodeRaw(uint16_t msg_id, const uint8_t* body, size_t len);

}  // namespace bs
