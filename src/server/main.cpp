// ==============================================================================
// main.cpp —— BattleServer 服务端程序入口
//
// 启动流程：
//   1. 解析命令行参数（--port / --io-threads / --log-level）
//   2. 初始化 Asio 事件循环 (io_context) 与 work_guard（防止无任务时提前退出）
//   3. 组装 MessageDispatcher 和 TcpServer 并开始监听端口
//   4. 启动 5 秒周期的 Metrics 监控打印定时器
//   5. 注册 Ctrl+C (SIGINT/SIGTERM) 信号处理，实现优雅停机
//   6. 启动工作线程池运行 io_context::run()，直到收到停机信号全部安全退出
// ==============================================================================

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/signal_set.hpp>
#include <asio/steady_timer.hpp>

#include "battle.pb.h"
#include "common/Constants.h"
#include "common/Log.h"
#include "common/Metrics.h"
#include "network/TcpServer.h"
#include "room/RoomManager.h"
#include "server/MessageDispatcher.h"

namespace {

struct ServerConfig {
    uint16_t port = bs::kDefaultPort;
    size_t io_threads = std::max<size_t>(1, std::thread::hardware_concurrency());
    std::string log_level = "info";
};

void PrintUsage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "  --port <N>         Listen port (default: " << bs::kDefaultPort << ")\n"
              << "  --io-threads <N>   Asio I/O thread count (default: hardware_concurrency)\n"
              << "  --log-level <lvl>  debug | info | warn | error (default: info)\n"
              << "  -h, --help         Show this help\n";
}

bool ParseArgs(int argc, char* argv[], ServerConfig& cfg) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            PrintUsage(argv[0]);
            return false;
        }
        if (arg == "--port" && i + 1 < argc) {
            const long p = std::strtol(argv[++i], nullptr, 10);
            if (p < 0 || p > 65535) {
                std::cerr << "Invalid --port value\n";
                return false;
            }
            cfg.port = static_cast<uint16_t>(p);
        } else if (arg == "--io-threads" && i + 1 < argc) {
            const long n = std::strtol(argv[++i], nullptr, 10);
            if (n <= 0 || n > 128) {
                std::cerr << "Invalid --io-threads value\n";
                return false;
            }
            cfg.io_threads = static_cast<size_t>(n);
        } else if (arg == "--log-level" && i + 1 < argc) {
            cfg.log_level = argv[++i];
            if (!bs::Logger::SetLevelFromString(cfg.log_level)) {
                std::cerr << "Invalid --log-level value: " << cfg.log_level << '\n';
                return false;
            }
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << '\n';
            PrintUsage(argv[0]);
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    GOOGLE_PROTOBUF_VERIFY_VERSION;

    ServerConfig cfg;
    if (!ParseArgs(argc, argv, cfg)) {
        google::protobuf::ShutdownProtobufLibrary();
        return 1;
    }

    LOG_INFO("BattleServer v" << bs::kServerVersion
             << " starting | port=" << cfg.port
             << " | io_threads=" << cfg.io_threads
             << " | log_level=" << cfg.log_level);

    asio::io_context io;
    // work_guard 保证即使暂时没有连接或异步操作，io.run() 也不会立刻返回退出
    auto work_guard = asio::make_work_guard(io);

    bs::RoomManager room_manager(io);
    bs::MessageDispatcher dispatcher(&room_manager);
    bs::TcpServer server(
        io,
        cfg.port,
        [&dispatcher](const std::shared_ptr<bs::Session>& session, const bs::Packet& pkt) {
            dispatcher.Dispatch(session, pkt);
        },
        [&room_manager](uint32_t closed_id, bs::CloseReason /*reason*/) {
            room_manager.OnSessionClosed(closed_id);
        });

    if (!server.StartListen()) {
        google::protobuf::ShutdownProtobufLibrary();
        return 1;
    }

    // 定期打印运行指标（连接数、收发包等）
    asio::steady_timer metrics_timer(io);
    std::atomic<bool> stopping{false};
    std::function<void()> schedule_metrics = [&]() {
        metrics_timer.expires_after(std::chrono::seconds(bs::kMetricsIntervalSec));
        metrics_timer.async_wait([&](const asio::error_code& ec) {
            if (ec || stopping.load()) {
                return;
            }
            LOG_INFO(bs::Metrics::Instance().FormatSummaryAndResetWindow());
            schedule_metrics();
        });
    };
    schedule_metrics();

    // 捕获 Ctrl+C (SIGINT) 与系统终止信号 (SIGTERM)，执行优雅停机
    asio::signal_set signals(io, SIGINT, SIGTERM);
    signals.async_wait([&](const asio::error_code& ec, int sig) {
        if (ec) {
            return;
        }
        LOG_INFO("Received signal " << sig << ", shutting down gracefully...");
        stopping.store(true);
        metrics_timer.cancel();
        room_manager.StopAll();
        server.Stop();
        // 释放 work_guard，让 io.run() 在所有剩余关闭回调处理完毕后自然退出
        work_guard.reset();
    });

    // 启动 (io_threads - 1) 个后台线程，当前主线程也一起参与 io.run()
    std::vector<std::thread> workers;
    workers.reserve(cfg.io_threads - 1);
    for (size_t i = 1; i < cfg.io_threads; ++i) {
        workers.emplace_back([&io]() { io.run(); });
    }
    io.run();

    for (auto& t : workers) {
        if (t.joinable()) {
            t.join();
        }
    }

    LOG_INFO("Final " << bs::Metrics::Instance().FormatSummaryAndResetWindow());
    LOG_INFO("BattleServer exited cleanly.");
    google::protobuf::ShutdownProtobufLibrary();
    return 0;
}
