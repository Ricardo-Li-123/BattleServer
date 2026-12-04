#pragma once

// ==============================================================================
// TcpServer.h —— 异步 TCP 服务器监听与 I/O 线程池管理
//
// 初学者导读：
//   TcpServer 的职责非常纯粹：
//   1. 在指定端口开启监听（acceptor）。
//   2. 每当有新客户端连入时，为其分配一个独立 strand 和自增 ID，包装成 Session。
//   3. 启动 N 个工作线程共同运行 io_context::run()，驱动所有异步读写与定时器。
// ==============================================================================

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>

#include "common/Constants.h"
#include "network/Session.h"
#include "network/SessionManager.h"

namespace bs {

class TcpServer {
public:
    using ExtraCloseHandler = std::function<void(uint32_t session_id, CloseReason reason)>;

    /// @param io 外部传入的事件循环（方便与信号处理、RoomManager、监控定时器共用）
    /// @param port 监听端口；传 0 时由操作系统自动分配空闲端口（单元测试非常有用）
    TcpServer(asio::io_context& io,
              uint16_t port,
              Session::PacketCallback on_packet,
              ExtraCloseHandler on_session_close = nullptr,
              uint64_t idle_timeout_ms = kIdleTimeoutMs);

    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    /// 绑定并开始监听，但不阻塞（需配合 RunThreads() 或外部 io.run()）
    bool StartListen();

    /// 启动指定数量的 I/O 工作线程运行 io_context（非阻塞，线程由 Stop() 负责 join）
    void StartThreads(size_t thread_count);

    /// 停止接收新连接、关闭所有现有 Session，并等待工作线程安全退出
    void Stop();

    /// 返回实际监听的端口号（当构造传入 port=0 时可用此方法获取系统分配的端口）
    uint16_t Port() const { return bound_port_; }

    SessionManager& GetSessionManager() { return session_manager_; }

private:
    void DoAccept();

    asio::io_context& io_;
    asio::ip::tcp::acceptor acceptor_;
    uint16_t listen_port_;
    uint16_t bound_port_ = 0;

    Session::PacketCallback on_packet_;
    ExtraCloseHandler on_session_close_;
    uint64_t idle_timeout_ms_;

    SessionManager session_manager_;
    std::atomic<uint32_t> next_session_id_{1};
    std::atomic<bool> stopping_{false};
    std::vector<std::thread> io_threads_;
};

}  // namespace bs
