#include "protocol/PacketCodec.h"

#include <algorithm>
#include <cstring>

#include "common/Constants.h"
#include "common/Log.h"

namespace bs {

namespace {

inline void WriteUint32BE(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);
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
    // 缓冲已空时直接重置偏移，避免无谓扩容
    if (read_pos_ == buf_.size()) {
        buf_.clear();
        read_pos_ = 0;
    }
    buf_.insert(buf_.end(), data, data + len);
}

PacketDecoder::Result PacketDecoder::Next(Packet& out) {
    const size_t avail = Buffered();
    if (avail < kPacketHeaderSize) {
        return Result::kNeedMore;
    }

    const uint8_t* head = buf_.data() + read_pos_;
    const uint32_t body_len = ReadUint32BE(head);
    if (body_len > kMaxBodyLen) {
        return Result::kError;
    }

    const size_t total_len = kPacketHeaderSize + static_cast<size_t>(body_len);
    if (avail < total_len) {
        return Result::kNeedMore;
    }

    out.msg_id = ReadUint16BE(head + 4);
    out.body.resize(body_len);
    if (body_len > 0) {
        std::memcpy(out.body.data(), head + kPacketHeaderSize, body_len);
    }

    read_pos_ += total_len;
    Compact();
    return Result::kOk;
}

void PacketDecoder::Compact() {
    if (read_pos_ == 0) {
        return;
    }
    if (read_pos_ >= buf_.size()) {
        buf_.clear();
        read_pos_ = 0;
        return;
    }
    if (read_pos_ > buf_.size() / 2) {
        const size_t remaining = buf_.size() - read_pos_;
        std::memmove(buf_.data(), buf_.data() + read_pos_, remaining);
        buf_.resize(remaining);
        read_pos_ = 0;
    }
}

BufferPtr EncodePacket(uint16_t msg_id, const google::protobuf::MessageLite& msg) {
    const size_t body_len = msg.ByteSizeLong();
    if (body_len > kMaxBodyLen) {
        LOG_ERROR("EncodePacket body_len=" << body_len
                  << " exceeds kMaxBodyLen=" << kMaxBodyLen);
        return nullptr;
    }

    auto buf = std::make_shared<Buffer>(kPacketHeaderSize + body_len);
    WriteUint32BE(buf->data(), static_cast<uint32_t>(body_len));
    WriteUint16BE(buf->data() + 4, msg_id);

    if (body_len > 0) {
        if (!msg.SerializeToArray(buf->data() + kPacketHeaderSize,
                                  static_cast<int>(body_len))) {
            LOG_ERROR("EncodePacket SerializeToArray failed for msg_id=" << msg_id);
            return nullptr;
        }
    }
    return buf;
}

BufferPtr EncodeRaw(uint16_t msg_id, const uint8_t* body, size_t len) {
    if (len > kMaxBodyLen) {
        return nullptr;
    }
    auto buf = std::make_shared<Buffer>(kPacketHeaderSize + len);
    WriteUint32BE(buf->data(), static_cast<uint32_t>(len));
    WriteUint16BE(buf->data() + 4, msg_id);
    if (len > 0 && body != nullptr) {
        std::memcpy(buf->data() + kPacketHeaderSize, body, len);
    }
    return buf;
}

}  // namespace bs
