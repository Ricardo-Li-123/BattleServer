// ==============================================================================
// test_integration.cpp —— 网络层集成测试（进程内真实 TCP 通信）
//
// 验证重点：
//   1. 心跳收发与粘包应答：进程内启动 TcpServer，用真实 TCP Socket 连入并发送心跳，
//      验证服务端正确回传 S2C_HEARTBEAT。
//   2. 空闲超时断开：构造短超时服务器（300ms），客户端静默不发包，验证被自动踢掉。
//   3. 恶意超长包防御：发送 body_len = 65537 的非法包头，验证服务端立刻断开连接。
// ==============================================================================

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include <asio/connect.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/read.hpp>
#include <asio/write.hpp>

#include "battle.pb.h"
#include "common/Constants.h"
#include "common/Metrics.h"
#include "network/TcpServer.h"
#include "protocol/PacketCodec.h"
#include "server/MessageDispatcher.h"

namespace bs {
namespace {

/// 辅助函数：从同步 socket 读取并解码一个完整数据包
bool ReadOnePacket(asio::ip::tcp::socket& sock, PacketDecoder& dec, Packet& out) {
    std::array<uint8_t, 1024> buf{};
    while (true) {
        const auto res = dec.Next(out);
        if (res == PacketDecoder::Result::kOk) {
            return true;
        }
        if (res == PacketDecoder::Result::kError) {
            return false;
        }
        asio::error_code ec;
        const size_t n = sock.read_some(asio::buffer(buf), ec);
        if (ec || n == 0) {
            return false;
        }
        dec.Feed(buf.data(), n);
    }
}

class NetworkIntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        Metrics::Instance().ResetForTest();
    }
};

TEST_F(NetworkIntegrationTest, HeartbeatAndStickyPackets) {
    asio::io_context server_io;
    auto work = asio::make_work_guard(server_io);
    MessageDispatcher dispatcher;

    TcpServer server(
        server_io,
        0,  // 传 0 让操作系统自动分配可用空闲端口，避免端口冲突
        [&dispatcher](const std::shared_ptr<Session>& s, const Packet& p) {
            dispatcher.Dispatch(s, p);
        });
    ASSERT_TRUE(server.StartListen());
    server.StartThreads(2);

    // 客户端用同步 Socket 连接 127.0.0.1:server.Port()
    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    asio::ip::tcp::endpoint ep(asio::ip::make_address("127.0.0.1"), server.Port());
    sock.connect(ep);

    // 一次拼接 5 个心跳包发送，模拟 TCP 粘包
    std::vector<uint8_t> sticky_buf;
    for (uint64_t i = 1; i <= 5; ++i) {
        battle::C2SHeartbeat req;
        req.set_client_time_ms(10000 + i);
        auto pkt = EncodePacket(battle::C2S_HEARTBEAT, req);
        ASSERT_NE(pkt, nullptr);
        sticky_buf.insert(sticky_buf.end(), pkt->begin(), pkt->end());
    }
    asio::write(sock, asio::buffer(sticky_buf));

    PacketDecoder dec;
    for (uint64_t i = 1; i <= 5; ++i) {
        Packet pkt;
        ASSERT_TRUE(ReadOnePacket(sock, dec, pkt));
        EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_HEARTBEAT));

        battle::S2CHeartbeat resp;
        ASSERT_TRUE(resp.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
        EXPECT_EQ(resp.client_time_ms(), 10000 + i);
        EXPECT_GT(resp.server_time_ms(), 0u);
    }

    asio::error_code ec;
    sock.close(ec);

    // 等待服务端处理完断开回调
    for (int i = 0; i < 40 && Metrics::Instance().CurrentConnections() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Metrics::Instance().CurrentConnections(), 0);
    EXPECT_EQ(Metrics::Instance().PacketsRecv(), 5u);

    work.reset();
    server.Stop();
}

TEST_F(NetworkIntegrationTest, IdleTimeoutDisconnectsSilentClient) {
    asio::io_context server_io;
    auto work = asio::make_work_guard(server_io);
    MessageDispatcher dispatcher;

    // 测试专用：将空闲超时设为 300ms
    TcpServer server(
        server_io,
        0,
        [&dispatcher](const std::shared_ptr<Session>& s, const Packet& p) {
            dispatcher.Dispatch(s, p);
        },
        nullptr,
        300);
    ASSERT_TRUE(server.StartListen());
    server.StartThreads(2);

    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    sock.connect(asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), server.Port()));

    // 连接后保持静默，等待服务端超时踢出；同步读应当收到 EOF/错误
    std::array<uint8_t, 64> tmp{};
    asio::error_code ec;
    const size_t n = sock.read_some(asio::buffer(tmp), ec);
    EXPECT_EQ(n, 0u);
    EXPECT_TRUE(ec);

    for (int i = 0; i < 40 && Metrics::Instance().CurrentConnections() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Metrics::Instance().CurrentConnections(), 0);
    EXPECT_GE(Metrics::Instance().CloseCount(CloseReason::kIdleTimeout), 1u);

    work.reset();
    server.Stop();
}

TEST_F(NetworkIntegrationTest, OversizedBodyLenClosesConnection) {
    asio::io_context server_io;
    auto work = asio::make_work_guard(server_io);
    MessageDispatcher dispatcher;

    TcpServer server(
        server_io,
        0,
        [&dispatcher](const std::shared_ptr<Session>& s, const Packet& p) {
            dispatcher.Dispatch(s, p);
        });
    ASSERT_TRUE(server.StartListen());
    server.StartThreads(2);

    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    sock.connect(asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), server.Port()));

    // 伪造恶意包头：body_len = 65537 (0x00010001)，超过 kMaxBodyLen (65536)
    const std::vector<uint8_t> bad_header = {0x00, 0x01, 0x00, 0x01, 0x03, 0xE8};
    asio::write(sock, asio::buffer(bad_header));

    std::array<uint8_t, 64> tmp{};
    asio::error_code ec;
    const size_t n = sock.read_some(asio::buffer(tmp), ec);
    EXPECT_EQ(n, 0u);
    EXPECT_TRUE(ec);

    for (int i = 0; i < 40 && Metrics::Instance().CurrentConnections() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Metrics::Instance().CurrentConnections(), 0);
    EXPECT_GE(Metrics::Instance().CloseCount(CloseReason::kProtocolError), 1u);

    work.reset();
    server.Stop();
}

}  // namespace
}  // namespace bs
