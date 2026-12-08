#include "protocol/PacketCodec.h"

#include <algorithm>
#include <cstring>

#include "common/Constants.h"
#include "common/Log.h"

namespace bs {

namespace {

// -------------------- 大端字节序（Big-Endian）读写辅助函数 --------------------
// 为什么手工移位而不是直接 memcpy 或用 htonl？
// 1. x86/x64 CPU 默认是小端序（低位字节在低地址），网络协议统一约定用大端序（高位在前）。
// 2. 用位运算显式读写，代码完全不依赖系统头文件（Windows 的 <winsock2.h> / Linux 的 <arpa/inet.h>），
//    真正做到零平台差异且无内存对齐（unaligned access）风险。

inline void WriteUint32BE(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);  // 最高 8 位放第 0 字节
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);          // 最低 8 位放第 3 字节
}

inline void WriteUint16BE(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[1] = static_cast<uint8_t>(v & 0xFF);
}

inline uint32_t ReadUint32BE(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8) |
           static_cast<uint32_t>(src[3]);
}

inline uint16_t ReadUint16BE(const uint8_t* src) {
    return static_cast<uint16_t>((static_cast<uint16_t>(src[0]) << 8) |
                                 static_cast<uint16_t>(src[1]));
}

}  // namespace

void PacketDecoder::Feed(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    // 如果之前的数据已经全部读完，直接清空复用容器，避免旧空间导致 vector 持续扩容
    if (read_pos_ == buf_.size()) {
        buf_.clear();
        read_pos_ = 0;
    }
    buf_.insert(buf_.end(), data, data + len);
}

PacketDecoder::Result PacketDecoder::Next(Packet& out) {
    const size_t avail = Buffered();

    // 第一步：检查是否够 6 字节包头。不够说明包头都没收全（半包），等待更多数据。
    if (avail < kPacketHeaderSize) {
        return Result::kNeedMore;
    }

    // 第二步：从包头前 4 字节读出 body_len（注意此时只“偷看”不移动 read_pos_，因为包体可能还没收全）
    const uint8_t* head = buf_.data() + read_pos_;
    const uint32_t body_len = ReadUint32BE(head);

    // 安全校验：如果恶意客户端伪造一个超大长度（如 1GB），直接报错并断开连接，防止内存溢出
    if (body_len > kMaxBodyLen) {
        return Result::kError;
    }

    // 第三步：检查剩余可读字节是否够一整个包（6 字节包头 + body_len 字节包体）
    const size_t total_len = kPacketHeaderSize + static_cast<size_t>(body_len);
    if (avail < total_len) {
        return Result::kNeedMore;  // 包体还没收全（半包），保持 read_pos_ 不变等待下次 Feed
    }

    // 第四步：数据完整，提取 msg_id（包头第 4~5 字节）和包体负载
    out.msg_id = ReadUint16BE(head + 4);
    out.body.resize(body_len);
    if (body_len > 0) {
        std::memcpy(out.body.data(), head + kPacketHeaderSize, body_len);
    }

    // 第五步：推进读游标，并按需压缩缓冲区；返回 kOk 后调用方通常会用 while 循环继续尝试拆下一个粘包
    read_pos_ += total_len;
    Compact();
    return Result::kOk;
}

void PacketDecoder::Compact() {
    if (read_pos_ == 0) {
        return;
    }
    // 情况 1：缓冲区刚好全部读完，直接 clear（O(1) 时间，且保留已分配的 capacity 供下次复用）
    if (read_pos_ >= buf_.size()) {
        buf_.clear();
        read_pos_ = 0;
        return;
    }
    // 情况 2：采用“惰性压缩”策略——只有当已消费的废数据超过总长度一半时才搬移内存。
    // 这样在一次处理几十个粘包时，不必每解一个包就执行一次 O(N) 的数组前移。
    if (read_pos_ > buf_.size() / 2) {
        const size_t remaining = buf_.size() - read_pos_;
        std::memmove(buf_.data(), buf_.data() + read_pos_, remaining);
        buf_.resize(remaining);
        read_pos_ = 0;
    }
}

BufferPtr EncodePacket(uint16_t msg_id, const google::protobuf::MessageLite& msg) {
    // 先询问 Protobuf 序列化需要多少字节，从而一次性从缓冲池申请精确大小的 Buffer
    const size_t body_len = msg.ByteSizeLong();
    if (body_len > kMaxBodyLen) {
        LOG_ERROR("EncodePacket body_len=" << body_len
                  << " exceeds kMaxBodyLen=" << kMaxBodyLen);
        return nullptr;
    }

    PooledBuffer* node = BufferPool::Instance().Acquire(kPacketHeaderSize + body_len);
    uint8_t* dst = node->data.data();

    // 写入 6 字节大端包头
    WriteUint32BE(dst, static_cast<uint32_t>(body_len));
    WriteUint16BE(dst + 4, msg_id);

    // 将 Protobuf 对象直接序列化到包头后面的连续内存中（空消息如 C2SCancelMatch 长度为 0，跳过）
    if (body_len > 0) {
        if (!msg.SerializeToArray(dst + kPacketHeaderSize, static_cast<int>(body_len))) {
            LOG_ERROR("EncodePacket SerializeToArray failed for msg_id=" << msg_id);
            BufferPool::Instance().Release(node);
            return nullptr;
        }
    }
    return BufferPtr(node);
}

BufferPtr EncodeRaw(uint16_t msg_id, const uint8_t* body, size_t len) {
    if (len > kMaxBodyLen) {
        return nullptr;
    }
    PooledBuffer* node = BufferPool::Instance().Acquire(kPacketHeaderSize + len);
    uint8_t* dst = node->data.data();
    WriteUint32BE(dst, static_cast<uint32_t>(len));
    WriteUint16BE(dst + 4, msg_id);
    if (len > 0 && body != nullptr) {
        std::memcpy(dst + kPacketHeaderSize, body, len);
    }
    return BufferPtr(node);
}

}  // namespace bs
