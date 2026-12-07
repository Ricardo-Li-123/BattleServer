// ==============================================================================
// BotClient.cpp —— 高并发异步压测机器人（单进程多 Bot 模型）
//
// 初学者导读：
//   为什么不在一个线程里跑一个机器人？
//   如果模拟 500 个并发玩家就开 500 个线程，操作系统光线程切换和栈内存（每线程 1~8MB）
//   就会把压测机自己拖垮。
//   本程序与服务端采用完全相同的“少量 I/O 线程 + 每个对象独立 Strand”模型：
//   4 个线程即可轻松驱动 500 ~ 2000 个虚拟玩家同时在线匹配、移动、开火与统计 RTT！
// ==============================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <asio/connect.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <asio/signal_set.hpp>
#include <asio/steady_timer.hpp>
#include <asio/strand.hpp>
#include <asio/write.hpp>

#include "battle.pb.h"
#include "common/Constants.h"
#include "common/Time.h"
#include "protocol/PacketCodec.h"

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct BotConfig {
    std::string host = "127.0.0.1";
    uint16_t port = bs::kDefaultPort;
    size_t bots = 500;
    uint32_t duration_sec = 600;
    size_t threads = 4;
    size_t ramp_per_sec = 50;
};

void PrintUsage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "  --host <ip>        Server IP (default: 127.0.0.1)\n"
              << "  --port <N>         Server port (default: " << bs::kDefaultPort << ")\n"
              << "  --bots <N>         Total virtual bots (default: 500)\n"
              << "  --duration <sec>   Test duration in seconds (default: 600)\n"
              << "  --threads <N>      I/O threads (default: 4)\n"
              << "  --ramp <N>         New connections per second (default: 50)\n";
}

bool ParseArgs(int argc, char* argv[], BotConfig& cfg) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            PrintUsage(argv[0]);
            return false;
        }
        if (arg == "--host" && i + 1 < argc) {
            cfg.host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            cfg.port = static_cast<uint16_t>(std::strtol(argv[++i], nullptr, 10));
        } else if (arg == "--bots" && i + 1 < argc) {
            cfg.bots = static_cast<size_t>(std::strtol(argv[++i], nullptr, 10));
        } else if (arg == "--duration" && i + 1 < argc) {
            cfg.duration_sec = static_cast<uint32_t>(std::strtol(argv[++i], nullptr, 10));
        } else if (arg == "--threads" && i + 1 < argc) {
            cfg.threads = std::max<size_t>(1, static_cast<size_t>(std::strtol(argv[++i], nullptr, 10)));
        } else if (arg == "--ramp" && i + 1 < argc) {
            cfg.ramp_per_sec = std::max<size_t>(1, static_cast<size_t>(std::strtol(argv[++i], nullptr, 10)));
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << '\n';
            PrintUsage(argv[0]);
            return false;
        }
    }
    return true;
}

/// 原子直方图（每桶 1 毫秒，覆盖 0 ~ 1000ms），用于统计输入 RTT 与心跳 RTT 的 Avg / P99
struct RttHistogram {
    static constexpr size_t kBuckets = 1000;
    std::array<std::atomic<uint32_t>, kBuckets> buckets{};
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> sum_ms{0};

    void Record(uint64_t ms) {
        count.fetch_add(1, std::memory_order_relaxed);
        sum_ms.fetch_add(ms, std::memory_order_relaxed);
        const size_t idx = std::min<size_t>(static_cast<size_t>(ms), kBuckets - 1);
        buckets[idx].fetch_add(1, std::memory_order_relaxed);
    }

    std::pair<double, uint64_t> SnapshotAndReset() {
        const uint64_t n = count.exchange(0, std::memory_order_relaxed);
        const uint64_t s = sum_ms.exchange(0, std::memory_order_relaxed);
        if (n == 0) {
            for (auto& b : buckets) {
                b.store(0, std::memory_order_relaxed);
            }
            return {0.0, 0};
        }
        const uint64_t target = (n * 99 + 99) / 100;
        uint64_t acc = 0;
        uint64_t p99 = 0;
        for (size_t i = 0; i < kBuckets; ++i) {
            const uint32_t c = buckets[i].exchange(0, std::memory_order_relaxed);
            acc += c;
            if (p99 == 0 && acc >= target) {
                p99 = static_cast<uint64_t>(i);
            }
        }
        return {static_cast<double>(s) / static_cast<double>(n), p99};
    }
};

struct BotStats {
    std::atomic<int64_t> online{0};
    std::atomic<int64_t> in_battle{0};
    std::atomic<uint64_t> game_overs{0};
    std::atomic<uint64_t> snapshots_window{0};
    std::atomic<uint64_t> errors{0};

    RttHistogram input_rtt_window;
    RttHistogram input_rtt_total;
    RttHistogram hb_rtt_total;
};

class Bot : public std::enable_shared_from_this<Bot> {
public:
    Bot(uint32_t id,
        asio::io_context& io,
        asio::ip::tcp::endpoint endpoint,
        BotStats& stats)
        : id_(id),
          endpoint_(std::move(endpoint)),
          strand_(asio::make_strand(io)),
          socket_(strand_),
          input_timer_(strand_),
          hb_timer_(strand_),
          rematch_timer_(strand_),
          stats_(stats),
          rng_(20261208u + id) {}

    void Start() {
        auto self = shared_from_this();
        asio::post(strand_, [self]() {
            if (self->stopped_) {
                return;
            }
            self->socket_.async_connect(
                self->endpoint_,
                [self](const asio::error_code& ec) {
                    if (self->stopped_) {
                        return;
                    }
                    if (ec) {
                        self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
                        self->CloseInStrand(false);
                        return;
                    }
                    asio::error_code opt_ec;
                    self->socket_.set_option(asio::ip::tcp::no_delay(true), opt_ec);
                    self->connected_ = true;
                    self->stats_.online.fetch_add(1, std::memory_order_relaxed);

                    self->DoRead();
                    self->ScheduleHeartbeat();
                    self->SendJoinMatch();
                });
        });
    }

    void Stop() {
        auto self = shared_from_this();
        asio::post(strand_, [self]() {
            self->CloseInStrand(true);
        });
    }

private:
    void Send(bs::BufferPtr buf) {
        if (stopped_ || !connected_ || !buf || buf->empty()) {
            return;
        }
        const bool was_empty = write_queue_.empty();
        write_queue_.push_back(std::move(buf));
        if (was_empty) {
            DoWrite();
        }
    }

    void DoWrite() {
        if (stopped_ || write_queue_.empty()) {
            return;
        }
        auto self = shared_from_this();
        asio::async_write(
            socket_,
            asio::buffer(*write_queue_.front()),
            [self](const asio::error_code& ec, size_t /*n*/) {
                if (self->stopped_) {
                    return;
                }
                if (ec) {
                    if (ec != asio::error::operation_aborted) {
                        self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
                        self->CloseInStrand(false);
                    }
                    return;
                }
                self->write_queue_.pop_front();
                if (!self->write_queue_.empty()) {
                    self->DoWrite();
                }
            });
    }

    void DoRead() {
        if (stopped_) {
            return;
        }
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(read_buf_),
            [self](const asio::error_code& ec, size_t n) {
                if (self->stopped_) {
                    return;
                }
                if (ec) {
                    if (ec != asio::error::operation_aborted) {
                        self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
                        self->CloseInStrand(false);
                    }
                    return;
                }
                self->decoder_.Feed(self->read_buf_.data(), n);
                bs::Packet pkt;
                while (true) {
                    const auto res = self->decoder_.Next(pkt);
                    if (res == bs::PacketDecoder::Result::kNeedMore) {
                        break;
                    }
                    if (res == bs::PacketDecoder::Result::kError) {
                        self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
                        self->CloseInStrand(false);
                        return;
                    }
                    self->HandlePacket(pkt);
                    if (self->stopped_) {
                        return;
                    }
                }
                self->DoRead();
            });
    }

    void HandlePacket(const bs::Packet& pkt) {
        switch (pkt.msg_id) {
            case battle::S2C_HEARTBEAT: {
                battle::S2CHeartbeat hb;
                if (hb.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
                    const uint64_t now_ms = bs::NowSteadyMs();
                    if (now_ms >= hb.client_time_ms()) {
                        stats_.hb_rtt_total.Record(now_ms - hb.client_time_ms());
                    }
                }
                break;
            }
            case battle::S2C_MATCH_SUCCESS: {
                battle::S2CMatchSuccess msg;
                if (!msg.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
                    return;
                }
                my_player_id_ = msg.your_player_id();
                has_opp_ = false;
                for (const auto& pi : msg.players()) {
                    if (pi.player_id() == my_player_id_) {
                        my_x_ = pi.spawn_pos().x();
                        my_y_ = pi.spawn_pos().y();
                    } else {
                        opp_x_ = pi.spawn_pos().x();
                        opp_y_ = pi.spawn_pos().y();
                        has_opp_ = true;
                    }
                }
                if (!in_battle_) {
                    in_battle_ = true;
                    stats_.in_battle.fetch_add(1, std::memory_order_relaxed);
                }
                next_seq_ = 1;
                pending_inputs_.clear();
                ticks_since_dir_change_ = 0;
                PickRandomMoveDir();
                next_input_time_ = std::chrono::steady_clock::now();
                ScheduleInputTick();
                break;
            }
            case battle::S2C_WORLD_SNAPSHOT: {
                stats_.snapshots_window.fetch_add(1, std::memory_order_relaxed);
                battle::S2CWorldSnapshot snap;
                if (!snap.ParseFromArray(pkt.body.data(), static_cast<int>(pkt.body.size()))) {
                    return;
                }
                const auto now = std::chrono::steady_clock::now();
                for (const auto& ps : snap.players()) {
                    if (ps.player_id() == my_player_id_) {
                        my_x_ = ps.pos().x();
                        my_y_ = ps.pos().y();
                        const uint32_t ack_seq = ps.last_processed_seq();
                        if (ack_seq > 0) {
                            auto it = pending_inputs_.find(ack_seq);
                            if (it != pending_inputs_.end()) {
                                const auto rtt_ms = static_cast<uint64_t>(
                                    std::chrono::duration_cast<std::chrono::milliseconds>(
                                        now - it->second)
                                        .count());
                                stats_.input_rtt_window.Record(rtt_ms);
                                stats_.input_rtt_total.Record(rtt_ms);
                            }
                            for (auto iter = pending_inputs_.begin(); iter != pending_inputs_.end();) {
                                if (iter->first <= ack_seq) {
                                    iter = pending_inputs_.erase(iter);
                                } else {
                                    ++iter;
                                }
                            }
                        }
                    } else if (ps.alive()) {
                        opp_x_ = ps.pos().x();
                        opp_y_ = ps.pos().y();
                        has_opp_ = true;
                    }
                }
                break;
            }
            case battle::S2C_GAME_OVER: {
                input_timer_.cancel();
                if (in_battle_) {
                    in_battle_ = false;
                    stats_.in_battle.fetch_sub(1, std::memory_order_relaxed);
                }
                stats_.game_overs.fetch_add(1, std::memory_order_relaxed);

                // 对局结束 1 秒后重新加入匹配，持续施压
                rematch_timer_.expires_after(std::chrono::seconds(1));
                auto self = shared_from_this();
                rematch_timer_.async_wait([self](const asio::error_code& ec) {
                    if (!ec && !self->stopped_) {
                        self->SendJoinMatch();
                    }
                });
                break;
            }
            case battle::S2C_ERROR: {
                stats_.errors.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            default:
                break;
        }
    }

    void SendJoinMatch() {
        battle::C2SJoinMatch req;
        req.set_player_name("Bot" + std::to_string(id_));
        Send(bs::EncodePacket(battle::C2S_JOIN_MATCH, req));
    }

    void PickRandomMoveDir() {
        std::uniform_real_distribution<float> angle_dist(0.0f, 2.0f * kPi);
        const float a = angle_dist(rng_);
        move_x_ = std::cos(a);
        move_y_ = std::sin(a);
    }

    void ScheduleInputTick() {
        if (stopped_ || !in_battle_) {
            return;
        }
        next_input_time_ += bs::kTickInterval;
        const auto now = std::chrono::steady_clock::now();
        if (now - next_input_time_ > 3 * bs::kTickInterval) {
            next_input_time_ = now;
        }
        input_timer_.expires_at(next_input_time_);
        auto self = shared_from_this();
        input_timer_.async_wait([self](const asio::error_code& ec) {
            if (ec || self->stopped_ || !self->in_battle_) {
                return;
            }
            self->SendPlayerInput();
            self->ScheduleInputTick();
        });
    }

    void SendPlayerInput() {
        if (++ticks_since_dir_change_ >= 20) {  // 每 1 秒变换一次移动方向
            ticks_since_dir_change_ = 0;
            PickRandomMoveDir();
        }

        std::uniform_int_distribution<int> fire_dist(0, 99);
        const bool is_fire = (fire_dist(rng_) < 30);  // 30% 概率开火

        const uint32_t seq = next_seq_++;
        battle::C2SPlayerInput req;
        req.set_seq(seq);
        req.mutable_move_dir()->set_x(move_x_);
        req.mutable_move_dir()->set_y(move_y_);
        if (has_opp_) {
            req.mutable_aim_dir()->set_x(opp_x_ - my_x_);
            req.mutable_aim_dir()->set_y(opp_y_ - my_y_);
        } else {
            req.mutable_aim_dir()->set_x(1.0f);
            req.mutable_aim_dir()->set_y(0.0f);
        }
        req.set_is_fire(is_fire);

        pending_inputs_[seq] = std::chrono::steady_clock::now();
        Send(bs::EncodePacket(battle::C2S_PLAYER_INPUT, req));
    }

    void ScheduleHeartbeat() {
        if (stopped_) {
            return;
        }
        hb_timer_.expires_after(std::chrono::milliseconds(bs::kHeartbeatIntervalMs));
        auto self = shared_from_this();
        hb_timer_.async_wait([self](const asio::error_code& ec) {
            if (ec || self->stopped_) {
                return;
            }
            battle::C2SHeartbeat hb;
            hb.set_client_time_ms(bs::NowSteadyMs());
            self->Send(bs::EncodePacket(battle::C2S_HEARTBEAT, hb));
            self->ScheduleHeartbeat();
        });
    }

    void CloseInStrand(bool graceful) {
        if (stopped_) {
            return;
        }
        stopped_ = true;
        (void)graceful;

        input_timer_.cancel();
        hb_timer_.cancel();
        rematch_timer_.cancel();

        asio::error_code ec;
        socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        socket_.close(ec);

        if (connected_) {
            connected_ = false;
            stats_.online.fetch_sub(1, std::memory_order_relaxed);
        }
        if (in_battle_) {
            in_battle_ = false;
            stats_.in_battle.fetch_sub(1, std::memory_order_relaxed);
        }
        write_queue_.clear();
        pending_inputs_.clear();
    }

    uint32_t id_;
    asio::ip::tcp::endpoint endpoint_;
    asio::strand<asio::io_context::executor_type> strand_;
    asio::ip::tcp::socket socket_;
    asio::steady_timer input_timer_;
    asio::steady_timer hb_timer_;
    asio::steady_timer rematch_timer_;
    BotStats& stats_;

    bool stopped_ = false;
    bool connected_ = false;
    bool in_battle_ = false;
    uint32_t my_player_id_ = 0;
    float my_x_ = 50.0f;
    float my_y_ = 50.0f;
    float opp_x_ = 50.0f;
    float opp_y_ = 50.0f;
    bool has_opp_ = false;
    float move_x_ = 1.0f;
    float move_y_ = 0.0f;
    int ticks_since_dir_change_ = 0;
    uint32_t next_seq_ = 1;
    std::chrono::steady_clock::time_point next_input_time_{};
    std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> pending_inputs_;

    std::array<uint8_t, bs::kReadBufferSize> read_buf_{};
    bs::PacketDecoder decoder_;
    std::deque<bs::BufferPtr> write_queue_;
    std::mt19937 rng_;
};

}  // namespace

int main(int argc, char* argv[]) {
    GOOGLE_PROTOBUF_VERIFY_VERSION;

    BotConfig cfg;
    if (!ParseArgs(argc, argv, cfg)) {
        google::protobuf::ShutdownProtobufLibrary();
        return 1;
    }

    std::cout << "[BotClient] target=" << cfg.host << ":" << cfg.port
              << " | bots=" << cfg.bots
              << " | duration=" << cfg.duration_sec << "s"
              << " | threads=" << cfg.threads
              << " | ramp=" << cfg.ramp_per_sec << "/s\n";

    asio::io_context io;
    auto work_guard = asio::make_work_guard(io);

    asio::ip::tcp::resolver resolver(io);
    asio::error_code resolve_ec;
    auto endpoints = resolver.resolve(cfg.host, std::to_string(cfg.port), resolve_ec);
    if (resolve_ec || endpoints.empty()) {
        std::cerr << "[BotClient] Failed to resolve " << cfg.host << ":" << cfg.port << '\n';
        google::protobuf::ShutdownProtobufLibrary();
        return 1;
    }
    const asio::ip::tcp::endpoint target_ep = *endpoints.begin();

    BotStats stats;
    std::vector<std::shared_ptr<Bot>> bots;
    bots.reserve(cfg.bots);
    for (size_t i = 0; i < cfg.bots; ++i) {
        bots.push_back(std::make_shared<Bot>(static_cast<uint32_t>(i + 1), io, target_ep, stats));
    }

    // 按 --ramp 速率平滑爬坡发起连接，所有控制定时器共用一个 strand 保证线程安全
    auto ctrl_strand = asio::make_strand(io);
    asio::steady_timer ramp_timer(ctrl_strand);
    size_t launched = 0;
    const size_t batch_size = std::max<size_t>(1, cfg.ramp_per_sec / 20);  // 每 50ms 发射一批
    bool stopping = false;

    std::function<void()> schedule_ramp = [&]() {
        if (stopping || launched >= bots.size()) {
            return;
        }
        const size_t end = std::min(bots.size(), launched + batch_size);
        for (; launched < end; ++launched) {
            bots[launched]->Start();
        }
        if (launched < bots.size()) {
            ramp_timer.expires_after(std::chrono::milliseconds(50));
            ramp_timer.async_wait([&](const asio::error_code& ec) {
                if (!ec && !stopping) {
                    schedule_ramp();
                }
            });
        }
    };
    asio::post(ctrl_strand, schedule_ramp);

    // 每 5 秒打印一次压测实时指标
    asio::steady_timer report_timer(ctrl_strand);
    std::function<void()> schedule_report = [&]() {
        report_timer.expires_after(std::chrono::seconds(5));
        report_timer.async_wait([&](const asio::error_code& ec) {
            if (ec || stopping) {
                return;
            }
            const auto [avg_rtt, p99_rtt] = stats.input_rtt_window.SnapshotAndReset();
            const uint64_t snaps = stats.snapshots_window.exchange(0, std::memory_order_relaxed);
            std::cout << "[BotMetrics] online=" << stats.online.load(std::memory_order_relaxed)
                      << " | in_battle=" << stats.in_battle.load(std::memory_order_relaxed)
                      << " | matches=" << (stats.game_overs.load(std::memory_order_relaxed) / 2)
                      << " | snap_rate=" << (snaps / 5) << "/s"
                      << " | input_rtt(avg=" << avg_rtt << "ms, p99=" << p99_rtt << "ms)"
                      << " | errors=" << stats.errors.load(std::memory_order_relaxed) << std::endl;
            schedule_report();
        });
    };
    asio::post(ctrl_strand, schedule_report);

    asio::steady_timer duration_timer(ctrl_strand);
    asio::signal_set signals(ctrl_strand, SIGINT, SIGTERM);

    auto shutdown_fn = [&]() {
        if (stopping) {
            return;
        }
        stopping = true;
        ramp_timer.cancel();
        report_timer.cancel();
        duration_timer.cancel();
        signals.cancel();
        for (const auto& b : bots) {
            b->Stop();
        }
        work_guard.reset();
    };

    duration_timer.expires_after(std::chrono::seconds(cfg.duration_sec));
    duration_timer.async_wait([&](const asio::error_code& ec) {
        if (!ec) {
            std::cout << "[BotClient] Duration " << cfg.duration_sec << "s reached, stopping..." << std::endl;
            shutdown_fn();
        }
    });

    signals.async_wait([&](const asio::error_code& ec, int /*sig*/) {
        if (!ec) {
            shutdown_fn();
        }
    });

    std::vector<std::thread> workers;
    workers.reserve(cfg.threads - 1);
    for (size_t i = 1; i < cfg.threads; ++i) {
        workers.emplace_back([&io]() { io.run(); });
    }
    io.run();

    for (auto& t : workers) {
        if (t.joinable()) {
            t.join();
        }
    }

    const auto [tot_in_avg, tot_in_p99] = stats.input_rtt_total.SnapshotAndReset();
    const auto [tot_hb_avg, tot_hb_p99] = stats.hb_rtt_total.SnapshotAndReset();
    std::cout << "=== BotClient Summary ===\n"
              << "bots=" << cfg.bots << ", duration=" << cfg.duration_sec << "s\n"
              << "completed_matches=" << (stats.game_overs.load() / 2) << '\n'
              << "input_rtt_ms: avg=" << tot_in_avg << ", p99=" << tot_in_p99 << '\n'
              << "heartbeat_rtt_ms: avg=" << tot_hb_avg << ", p99=" << tot_hb_p99 << '\n'
              << "errors=" << stats.errors.load() << '\n';

    google::protobuf::ShutdownProtobufLibrary();
    return (stats.errors.load() == 0) ? 0 : 2;
}
