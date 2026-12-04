#include "network/TcpServer.h"

#include <utility>

#include <asio/strand.hpp>

#include "common/Log.h"

namespace bs {

TcpServer::TcpServer(asio::io_context& io,
                     uint16_t port,
                     Session::PacketCallback on_packet,
                     ExtraCloseHandler on_session_close,
                     uint64_t idle_timeout_ms)
    : io_(io),
      acceptor_(io),
      listen_port_(port),
      on_packet_(std::move(on_packet)),
      on_session_close_(std::move(on_session_close)),
      idle_timeout_ms_(idle_timeout_ms) {}

TcpServer::~TcpServer() {
    Stop();
}

bool TcpServer::StartListen() {
    asio::error_code ec;
    asio::ip::tcp::endpoint ep(asio::ip::tcp::v4(), listen_port_);

    acceptor_.open(ep.protocol(), ec);
    if (ec) {
        LOG_ERROR("TcpServer acceptor open failed: " << ec.message());
        return false;
    }

    // SO_REUSEADDR 允许服务端重启后立刻复用处于 TIME_WAIT 状态的同一端口
    acceptor_.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
    if (ec) {
        LOG_WARN("TcpServer reuse_address failed: " << ec.message());
    }

    acceptor_.bind(ep, ec);
    if (ec) {
        LOG_ERROR("TcpServer bind port " << listen_port_ << " failed: " << ec.message());
        return false;
    }

    acceptor_.listen(asio::socket_base::max_listen_connections, ec);
    if (ec) {
        LOG_ERROR("TcpServer listen failed: " << ec.message());
        return false;
    }

    bound_port_ = acceptor_.local_endpoint(ec).port();
    LOG_INFO("TcpServer listening on 0.0.0.0:" << bound_port_);
    DoAccept();
    return true;
}

void TcpServer::StartThreads(size_t thread_count) {
    if (thread_count == 0) {
        thread_count = 1;
    }
    io_threads_.reserve(thread_count);
    for (size_t i = 0; i < thread_count; ++i) {
        io_threads_.emplace_back([this]() { io_.run(); });
    }
}

void TcpServer::Stop() {
    if (stopping_.exchange(true)) {
        return;  // 防止重复 Stop
    }

    asio::error_code ec;
    acceptor_.close(ec);
    session_manager_.CloseAll();

    // 如果是由 TcpServer 自己管理的工作线程：
    // 先短暂等待 CloseAll() 投递的 CloseInStrand 任务完成，再停止 io_context 并回收线程
    if (!io_threads_.empty()) {
        for (int i = 0; i < 40 && session_manager_.Count() > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        io_.stop();
        for (auto& t : io_threads_) {
            if (t.joinable()) {
                t.join();
            }
        }
        io_threads_.clear();
    }
}

void TcpServer::DoAccept() {
    if (stopping_.load()) {
        return;
    }

    // 关键点：直接为即将连入的 socket 分配一个独立 strand（asio::make_strand(io_)），
    // 这样新创建的 Session 从第一刻起就自带串行执行上下文。
    acceptor_.async_accept(
        asio::make_strand(io_),
        [this](const asio::error_code& ec, asio::ip::tcp::socket socket) {
            if (stopping_.load()) {
                return;
            }
            if (!ec) {
                // 游戏服务器属于低延迟场景，关闭 Nagle 算法（TCP_NODELAY），
                // 让小数据包（如操作输入、状态快照）立即发出，不等待凑满整包。
                asio::error_code opt_ec;
                socket.set_option(asio::ip::tcp::no_delay(true), opt_ec);

                const uint32_t sid = next_session_id_.fetch_add(1, std::memory_order_relaxed);
                auto session = std::make_shared<Session>(
                    sid,
                    std::move(socket),
                    on_packet_,
                    [this](uint32_t closed_id, CloseReason reason) {
                        session_manager_.Remove(closed_id);
                        if (on_session_close_) {
                            on_session_close_(closed_id, reason);
                        }
                    },
                    idle_timeout_ms_);

                session_manager_.Add(session);
                session->Start();
            } else if (ec != asio::error::operation_aborted) {
                LOG_WARN("TcpServer accept error: " << ec.message());
            }
            DoAccept();
        });
}

}  // namespace bs
