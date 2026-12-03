#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "battle.pb.h"
#include "common/Constants.h"
#include "protocol/PacketCodec.h"

namespace bs {
namespace {

TEST(PacketCodecTest, ProtobufRoundTrip) {
    battle::C2SPlayerInput req;
    req.set_seq(42);
    req.mutable_move_dir()->set_x(0.6f);
    req.mutable_move_dir()->set_y(-0.8f);
    req.mutable_aim_dir()->set_x(1.0f);
    req.mutable_aim_dir()->set_y(0.0f);
    req.set_is_fire(true);

    BufferPtr encoded = EncodePacket(battle::C2S_PLAYER_INPUT, req);
    ASSERT_NE(encoded, nullptr);

    PacketDecoder dec;
    dec.Feed(encoded->data(), encoded->size());

    Packet pkt;
    EXPECT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::C2S_PLAYER_INPUT));
    EXPECT_EQ(dec.Buffered(), 0u);

    battle::C2SPlayerInput parsed;
    ASSERT_TRUE(parsed.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
    EXPECT_EQ(parsed.seq(), 42u);
    EXPECT_FLOAT_EQ(parsed.move_dir().x(), 0.6f);
    EXPECT_FLOAT_EQ(parsed.move_dir().y(), -0.8f);
    EXPECT_TRUE(parsed.is_fire());

    EXPECT_EQ(dec.Next(pkt), PacketDecoder::Result::kNeedMore);
}

TEST(PacketCodecTest, EmptyBody) {
    battle::C2SCancelMatch cancel;
    BufferPtr encoded = EncodePacket(battle::C2S_CANCEL_MATCH, cancel);
    ASSERT_NE(encoded, nullptr);
    EXPECT_EQ(encoded->size(), kPacketHeaderSize);

    PacketDecoder dec;
    dec.Feed(encoded->data(), encoded->size());

    Packet pkt;
    ASSERT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::C2S_CANCEL_MATCH));
    EXPECT_TRUE(pkt.body.empty());
    EXPECT_EQ(dec.Buffered(), 0u);

    BufferPtr raw_empty = EncodeRaw(1234, nullptr, 0);
    ASSERT_NE(raw_empty, nullptr);
    dec.Feed(raw_empty->data(), raw_empty->size());
    ASSERT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.msg_id, 1234u);
    EXPECT_TRUE(pkt.body.empty());
}

TEST(PacketCodecTest, BigEndianWireFormat) {
    const uint8_t payload[] = {0xAA, 0xBB, 0xCC};
    // body_len = 3 -> 00 00 00 03
    // msg_id = 0x07D1 (2001) -> 07 D1
    BufferPtr encoded = EncodeRaw(0x07D1, payload, sizeof(payload));
    ASSERT_NE(encoded, nullptr);

    const std::vector<uint8_t> expected = {
        0x00, 0x00, 0x00, 0x03,
        0x07, 0xD1,
        0xAA, 0xBB, 0xCC,
    };
    EXPECT_EQ(*encoded, expected);

    PacketDecoder dec;
    dec.Feed(expected.data(), expected.size());
    Packet pkt;
    ASSERT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.msg_id, 0x07D1u);
    EXPECT_EQ(pkt.body, (std::vector<uint8_t>{0xAA, 0xBB, 0xCC}));
}

TEST(PacketCodecTest, ByteByByteFeed) {
    const std::vector<uint8_t> payload = {1, 2, 3, 4, 5};
    BufferPtr encoded = EncodeRaw(1000, payload.data(), payload.size());
    ASSERT_NE(encoded, nullptr);

    PacketDecoder dec;
    Packet pkt;
    for (size_t i = 0; i + 1 < encoded->size(); ++i) {
        dec.Feed(&(*encoded)[i], 1);
        EXPECT_EQ(dec.Next(pkt), PacketDecoder::Result::kNeedMore);
    }

    dec.Feed(&encoded->back(), 1);
    ASSERT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.msg_id, 1000u);
    EXPECT_EQ(pkt.body, payload);
    EXPECT_EQ(dec.Buffered(), 0u);
}

TEST(PacketCodecTest, BodyLenLimit) {
    // 恰好等于 kMaxBodyLen (65536) 应该成功
    std::vector<uint8_t> max_payload(kMaxBodyLen, 0x5A);
    BufferPtr ok_buf = EncodeRaw(2002, max_payload.data(), max_payload.size());
    ASSERT_NE(ok_buf, nullptr);

    PacketDecoder dec;
    dec.Feed(ok_buf->data(), ok_buf->size());
    Packet pkt;
    ASSERT_EQ(dec.Next(pkt), PacketDecoder::Result::kOk);
    EXPECT_EQ(pkt.body.size(), kMaxBodyLen);

    // 超过 kMaxBodyLen: 65537 = 0x00010001
    EXPECT_EQ(EncodeRaw(2002, nullptr, kMaxBodyLen + 1), nullptr);

    const std::vector<uint8_t> bad_header = {0x00, 0x01, 0x00, 0x01, 0x03, 0xE8};
    PacketDecoder err_dec;
    err_dec.Feed(bad_header.data(), bad_header.size());
    EXPECT_EQ(err_dec.Next(pkt), PacketDecoder::Result::kError);
}

TEST(PacketCodecTest, Random10000PacketsStickyAndSplit) {
    constexpr size_t kNumPackets = 10000;
    std::mt19937 rng(20261203u);
    std::uniform_int_distribution<uint32_t> msg_dist(1, 65535);
    std::uniform_int_distribution<size_t> len_dist(0, 4096);
    std::uniform_int_distribution<uint32_t> byte_dist(0, 255);
    std::uniform_int_distribution<size_t> chunk_dist(1, 8192);

    std::vector<Packet> expected;
    expected.reserve(kNumPackets);
    std::vector<uint8_t> wire_stream;

    for (size_t i = 0; i < kNumPackets; ++i) {
        Packet p;
        p.msg_id = static_cast<uint16_t>(msg_dist(rng));
        const size_t len = len_dist(rng);
        p.body.resize(len);
        for (size_t j = 0; j < len; ++j) {
            p.body[j] = static_cast<uint8_t>(byte_dist(rng));
        }

        BufferPtr encoded = EncodeRaw(p.msg_id, p.body.data(), p.body.size());
        ASSERT_NE(encoded, nullptr);
        wire_stream.insert(wire_stream.end(), encoded->begin(), encoded->end());
        expected.push_back(std::move(p));
    }

    PacketDecoder dec;
    std::vector<Packet> actual;
    actual.reserve(kNumPackets);

    size_t offset = 0;
    while (offset < wire_stream.size()) {
        const size_t chunk = std::min(chunk_dist(rng), wire_stream.size() - offset);
        dec.Feed(wire_stream.data() + offset, chunk);
        offset += chunk;

        Packet out;
        PacketDecoder::Result res;
        while ((res = dec.Next(out)) == PacketDecoder::Result::kOk) {
            actual.push_back(std::move(out));
        }
        ASSERT_EQ(res, PacketDecoder::Result::kNeedMore);
    }

    EXPECT_EQ(dec.Buffered(), 0u);
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < kNumPackets; ++i) {
        EXPECT_EQ(actual[i].msg_id, expected[i].msg_id) << "index=" << i;
        EXPECT_EQ(actual[i].body, expected[i].body) << "index=" << i;
    }
}

}  // namespace
}  // namespace bs
