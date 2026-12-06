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
#include <atomic>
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
#include "room/RoomManager.h"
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

TEST_F(NetworkIntegrationTest, MatchCancelDisconnectAndSnapshotFlow) {
    asio::io_context server_io;
    auto work = asio::make_work_guard(server_io);
    RoomManager room_mgr(server_io);
    MessageDispatcher dispatcher(&room_mgr);

    TcpServer server(
        server_io,
        0,
        [&dispatcher](const std::shared_ptr<Session>& s, const Packet& p) {
            dispatcher.Dispatch(s, p);
        },
        [&room_mgr](uint32_t closed_id, CloseReason /*reason*/) {
            room_mgr.OnSessionClosed(closed_id);
        });
    ASSERT_TRUE(server.StartListen());
    server.StartThreads(2);

    const auto ep = asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), server.Port());
    asio::io_context client_io;

    // 1. 客户端 A 加入匹配后取消匹配，客户端 B 加入匹配，不应成团
    asio::ip::tcp::socket sock_a(client_io);
    sock_a.connect(ep);
    {
        battle::C2SJoinMatch join;
        join.set_player_name("Alice");
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, join)));
        std::this_thread::sleep_for(std::chrono::milliseconds(30));

        battle::C2SCancelMatch cancel;
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_CANCEL_MATCH, cancel)));
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }

    asio::ip::tcp::socket sock_b(client_io);
    sock_b.connect(ep);
    {
        battle::C2SJoinMatch join;
        join.set_player_name("Bob");
        asio::write(sock_b, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, join)));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_EQ(Metrics::Instance().CurrentRooms(), 0);

    // 2. Alice 再次加入匹配 -> 双方应收到 S2C_MATCH_SUCCESS，并开始收到连续快照
    {
        battle::C2SJoinMatch join;
        join.set_player_name("Alice");
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, join)));
    }

    PacketDecoder dec_a, dec_b;
    Packet pkt;
    ASSERT_TRUE(ReadOnePacket(sock_a, dec_a, pkt));
    EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_MATCH_SUCCESS));
    battle::S2CMatchSuccess match_a;
    ASSERT_TRUE(match_a.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));

    ASSERT_TRUE(ReadOnePacket(sock_b, dec_b, pkt));
    EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_MATCH_SUCCESS));
    battle::S2CMatchSuccess match_b;
    ASSERT_TRUE(match_b.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
    EXPECT_EQ(match_a.room_id(), match_b.room_id());
    EXPECT_NE(match_a.your_player_id(), match_b.your_player_id());
    EXPECT_EQ(Metrics::Instance().CurrentRooms(), 1);

    // Alice 发送一条移动输入，等待 3 帧快照并验证 tick 连续递增
    {
        battle::C2SPlayerInput in;
        in.set_seq(1);
        in.mutable_move_dir()->set_x(1.0f);
        in.mutable_aim_dir()->set_x(1.0f);
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_PLAYER_INPUT, in)));
    }

    uint64_t prev_tick = 0;
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(ReadOnePacket(sock_a, dec_a, pkt));
        EXPECT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_WORLD_SNAPSHOT));
        battle::S2CWorldSnapshot snap;
        ASSERT_TRUE(snap.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
        EXPECT_EQ(snap.server_tick(), prev_tick + 1);
        prev_tick = snap.server_tick();
    }

    // 3. Bob 断开连接 -> Alice 应收到 S2C_PLAYER_LEFT
    asio::error_code ec;
    sock_b.close(ec);

    bool got_player_left = false;
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(ReadOnePacket(sock_a, dec_a, pkt));
        if (pkt.msg_id == static_cast<uint16_t>(battle::S2C_PLAYER_LEFT)) {
            battle::S2CPlayerLeft left;
            ASSERT_TRUE(left.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
            EXPECT_EQ(left.player_id(), match_b.your_player_id());
            got_player_left = true;
            break;
        }
    }
    EXPECT_TRUE(got_player_left);

    sock_a.close(ec);
    room_mgr.StopAll();
    work.reset();
    server.Stop();
}

TEST_F(NetworkIntegrationTest, FullBattleMatchKillSettlementAndRematch) {
    asio::io_context server_io;
    auto work = asio::make_work_guard(server_io);
    RoomManager room_mgr(server_io);
    MessageDispatcher dispatcher(&room_mgr);

    TcpServer server(
        server_io,
        0,
        [&dispatcher](const std::shared_ptr<Session>& s, const Packet& p) {
            dispatcher.Dispatch(s, p);
        },
        [&room_mgr](uint32_t closed_id, CloseReason /*reason*/) {
            room_mgr.OnSessionClosed(closed_id);
        });
    ASSERT_TRUE(server.StartListen());
    server.StartThreads(2);

    const auto ep = asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), server.Port());
    asio::io_context client_io;
    asio::ip::tcp::socket sock_a(client_io);
    asio::ip::tcp::socket sock_b(client_io);
    sock_a.connect(ep);
    sock_b.connect(ep);

    // 1. 第一局：双方加入匹配
    {
        battle::C2SJoinMatch j1;
        j1.set_player_name("Target");
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, j1)));

        battle::C2SJoinMatch j2;
        j2.set_player_name("Shooter");
        asio::write(sock_b, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, j2)));
    }

    PacketDecoder dec_a, dec_b;
    Packet pkt;
    ASSERT_TRUE(ReadOnePacket(sock_a, dec_a, pkt));
    ASSERT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_MATCH_SUCCESS));
    battle::S2CMatchSuccess match_a;
    ASSERT_TRUE(match_a.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));

    ASSERT_TRUE(ReadOnePacket(sock_b, dec_b, pkt));
    ASSERT_EQ(pkt.msg_id, static_cast<uint16_t>(battle::S2C_MATCH_SUCCESS));
    battle::S2CMatchSuccess match_b;
    ASSERT_TRUE(match_b.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));

    // 2. 从 S2CMatchSuccess 动态读取自己与对手的出生点（因多线程并发 JoinMatch 顺序不固定）
    float my_x = 0.0f, my_y = 0.0f;
    float opp_x = 0.0f, opp_y = 0.0f;
    for (const auto& pi : match_b.players()) {
        if (pi.player_id() == match_b.your_player_id()) {
            my_x = pi.spawn_pos().x();
            my_y = pi.spawn_pos().y();
        } else {
            opp_x = pi.spawn_pos().x();
            opp_y = pi.spawn_pos().y();
        }
    }
    const float aim_dx = opp_x - my_x;
    const float aim_dy = opp_y - my_y;

    // Shooter 一边朝对手移动一边连续开火，Target 站桩
    uint32_t seq_b = 1;
    bool got_over_a = false;
    std::atomic<bool> got_over_b{false};
    bool saw_damage = false;
    battle::S2CGameOver over_a, over_b;

    std::thread sender([&]() {
        while (!got_over_b.load() && seq_b <= 150) {
            battle::C2SPlayerInput in;
            in.set_seq(seq_b++);
            in.mutable_move_dir()->set_x(aim_dx);
            in.mutable_move_dir()->set_y(aim_dy);
            in.mutable_aim_dir()->set_x(aim_dx);
            in.mutable_aim_dir()->set_y(aim_dy);
            in.set_is_fire(true);
            asio::error_code ec;
            asio::write(sock_b, asio::buffer(*EncodePacket(battle::C2S_PLAYER_INPUT, in)), ec);
            if (ec) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
    });
    struct ThreadJoiner {
        std::thread& t;
        std::atomic<bool>& stop;
        ~ThreadJoiner() {
            stop.store(true);
            if (t.joinable()) {
                t.join();
            }
        }
    } joiner{sender, got_over_b};

    while (!got_over_a || !got_over_b.load()) {
        if (!got_over_a) {
            ASSERT_TRUE(ReadOnePacket(sock_a, dec_a, pkt));
            if (pkt.msg_id == static_cast<uint16_t>(battle::S2C_WORLD_SNAPSHOT)) {
                battle::S2CWorldSnapshot snap;
                ASSERT_TRUE(snap.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
                for (const auto& ps : snap.players()) {
                    if (ps.player_id() == match_a.your_player_id() && ps.hp() < kPlayerHp) {
                        saw_damage = true;
                    }
                }
            } else if (pkt.msg_id == static_cast<uint16_t>(battle::S2C_GAME_OVER)) {
                ASSERT_TRUE(over_a.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
                got_over_a = true;
            }
        }
        if (!got_over_b.load()) {
            ASSERT_TRUE(ReadOnePacket(sock_b, dec_b, pkt));
            if (pkt.msg_id == static_cast<uint16_t>(battle::S2C_GAME_OVER)) {
                ASSERT_TRUE(over_b.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size())));
                got_over_b.store(true);
            }
        }
    }
    got_over_b.store(true);
    if (sender.joinable()) {
        sender.join();
    }

    EXPECT_TRUE(saw_damage);
    EXPECT_EQ(over_a.winner_id(), match_b.your_player_id());
    EXPECT_EQ(over_a.reason(), battle::REASON_LAST_ALIVE);
    EXPECT_EQ(over_b.winner_id(), match_b.your_player_id());

    // 3. 验证房间延迟销毁后房间数归零
    for (int i = 0; i < 40 && Metrics::Instance().CurrentRooms() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Metrics::Instance().CurrentRooms(), 0);
    EXPECT_GE(Metrics::Instance().TotalMatches(), 1u);

    // 4. 同一批连接不重连，直接再次发起匹配，验证状态已恢复 kLobby 可正常开启第二局
    {
        battle::C2SJoinMatch j1;
        j1.set_player_name("Target");
        asio::write(sock_a, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, j1)));

        battle::C2SJoinMatch j2;
        j2.set_player_name("Shooter");
        asio::write(sock_b, asio::buffer(*EncodePacket(battle::C2S_JOIN_MATCH, j2)));
    }

    auto read_until_match = [&](asio::ip::tcp::socket& s, PacketDecoder& d,
                                battle::S2CMatchSuccess& out) -> bool {
        for (int i = 0; i < 20; ++i) {
            if (!ReadOnePacket(s, d, pkt)) {
                return false;
            }
            if (pkt.msg_id == static_cast<uint16_t>(battle::S2C_MATCH_SUCCESS)) {
                return out.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()));
            }
        }
        return false;
    };

    battle::S2CMatchSuccess rematch_a, rematch_b;
    ASSERT_TRUE(read_until_match(sock_a, dec_a, rematch_a));
    ASSERT_TRUE(read_until_match(sock_b, dec_b, rematch_b));
    EXPECT_GT(rematch_a.room_id(), match_a.room_id());
    EXPECT_EQ(rematch_a.room_id(), rematch_b.room_id());
    EXPECT_EQ(Metrics::Instance().CurrentRooms(), 1);

    asio::error_code ec;
    sock_a.close(ec);
    sock_b.close(ec);
    room_mgr.StopAll();
    work.reset();
    server.Stop();
}

}  // namespace
}  // namespace bs
