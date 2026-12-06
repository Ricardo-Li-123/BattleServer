#include "network/Session.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <asio/post.hpp>
#include <asio/write.hpp>

#include "common/Log.h"
#include "common/Time.h"
#include "room/BattleRoom.h"
#include "room/RoomEvent.h"

namespace bs {

Session::Session(uint32_t id,
                 asio::ip::tcp::socket socket,
                 PacketCallback on_packet,
                 CloseCallback on_close,
                 uint64_t idle_timeout_ms)
    : id_(id),
      socket_(std::move(socket)),
      // 定时器绑定到 socket 相同的 strand，确保定时回调与网络读写回调串行
      idle_timer_(socket_.get_executor()),
      on_packet_(std::move(on_packet)),
      on_close_(std::move(on_close)),
      idle_timeout_ms_(idle_timeout_ms) {}

void Session::Start() {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self]() {
        if (self->state_ == State::kClosed) {
            return;
        }
        Metrics::Instance().OnConnect();
        self->last_recv_ms_ = NowSteadyMs();
        self->DoRead();
        self->ScheduleIdleCheck();
    });
}

void Session::Send(BufferPtr buf) {
    if (!buf || buf->empty()) {
        return;
    }
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self, buf = std::move(buf)]() mutable {
        self->SendInStrand(std::move(buf));
    });
}

void Session::Close(CloseReason reason) {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self, reason]() {
        self->CloseInStrand(reason);
    });
}

void Session::BindRoom(std::weak_ptr<BattleRoom> room) {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self, room = std::move(room)]() mutable {
        if (self->state_ == State::kClosed) {
            // 若在 BindRoom 投递期间连接恰好已关闭，补发一次 LeaveEvent 通知房间
            if (auto r = room.lock()) {
                r->PushEvent(LeaveEvent{self->id_});
            }
            return;
        }
        self->room_ = std::move(room);
        self->state_ = State::kInBattle;
    });
}

void Session::UnbindRoom() {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self]() {
        if (self->state_ == State::kClosed) {
            return;
        }
        self->room_.reset();
        self->state_ = State::kLobby;
    });
}

void Session::DoRead() {
    if (state_ == State::kClosed) {
        return;
    }
    // 捕获 shared_from_this() 延长 Session 生命周期，直到该异步操作回调完成
    auto self = shared_from_this();
    socket_.async_read_some(
        asio::buffer(read_buf_),
        [self](const asio::error_code& ec, size_t bytes_transferred) {
            self->OnRead(ec, bytes_transferred);
        });
}

void Session::OnRead(const asio::error_code& ec, size_t bytes_transferred) {
    if (state_ == State::kClosed) {
        return;
    }
    if (ec) {
        // operation_aborted 表示我们主动取消了 I/O（通常已在 CloseInStrand 中处理）
        if (ec == asio::error::operation_aborted) {
            return;
        }
        if (ec == asio::error::eof || ec == asio::error::connection_reset) {
            CloseInStrand(CloseReason::kPeerClosed);
        } else {
            LOG_DEBUG("Session " << id_ << " read error: " << ec.message());
            CloseInStrand(CloseReason::kReadError);
        }
        return;
    }

    // 只要收到任何数据，就刷新最后活跃时间，重置心跳超时计时
    last_recv_ms_ = NowSteadyMs();

    // 将刚收到的字节流喂给拆包状态机，然后用 while 循环拆出所有完整包（处理粘包）
    decoder_.Feed(read_buf_.data(), bytes_transferred);
    Packet pkt;
    while (true) {
        const auto res = decoder_.Next(pkt);
        if (res == PacketDecoder::Result::kNeedMore) {
            break;
        }
        if (res == PacketDecoder::Result::kError) {
            LOG_WARN("Session " << id_ << " protocol error (invalid frame)");
            CloseInStrand(CloseReason::kProtocolError);
            return;
        }

        Metrics::Instance().OnPacketRecv(kPacketHeaderSize + pkt.body.size());
        if (on_packet_) {
            on_packet_(shared_from_this(), pkt);
        }
        // 业务回调内部有可能触发了 Close，必须立刻中止后续读循环
        if (state_ == State::kClosed) {
            return;
        }
    }

    DoRead();
}

void Session::SendInStrand(BufferPtr buf) {
    if (state_ == State::kClosed) {
        return;
    }

    // 背压保护：如果客户端网络卡死或恶意不收包，写队列会无限积压耗尽内存。
    // 超过阈值直接断开该慢客户端，保护服务端整体稳定。
    if (write_queue_.size() >= kMaxPendingPackets ||
        pending_bytes_ + buf->size() > kMaxPendingBytes) {
        LOG_WARN("Session " << id_ << " send queue overflow (packets="
                 << write_queue_.size() << ", bytes=" << pending_bytes_ << ")");
        CloseInStrand(CloseReason::kSendOverflow);
        return;
    }

    const bool was_empty = write_queue_.empty();
    pending_bytes_ += buf->size();
    write_queue_.push_back(std::move(buf));

    // 只有之前队列为空时才需要主动启动 DoWrite()；
    // 若非空，说明当前已有 async_write 正在进行，它完成后会自动取下一条发送。
    if (was_empty) {
        DoWrite();
    }
}

void Session::DoWrite() {
    if (state_ == State::kClosed || write_queue_.empty()) {
        return;
    }
    const BufferPtr& front = write_queue_.front();
    auto self = shared_from_this();
    asio::async_write(
        socket_,
        asio::buffer(*front),
        [self](const asio::error_code& ec, size_t bytes_transferred) {
            self->OnWrite(ec, bytes_transferred);
        });
}

void Session::OnWrite(const asio::error_code& ec, size_t bytes_transferred) {
    if (state_ == State::kClosed) {
        return;
    }
    if (ec) {
        if (ec != asio::error::operation_aborted) {
            LOG_DEBUG("Session " << id_ << " write error: " << ec.message());
            CloseInStrand(CloseReason::kWriteError);
        }
        return;
    }

    Metrics::Instance().OnPacketSent(bytes_transferred);
    pending_bytes_ -= write_queue_.front()->size();
    write_queue_.pop_front();

    if (!write_queue_.empty()) {
        DoWrite();
    }
}

void Session::ScheduleIdleCheck() {
    if (state_ == State::kClosed) {
        return;
    }
    // 常规 10s 超时时每 1s 检查一次；测试传小超时（如 500ms）时按 1/4 间隔检查
    const uint64_t interval_ms =
        std::min<uint64_t>(1000, std::max<uint64_t>(50, idle_timeout_ms_ / 4));

    idle_timer_.expires_after(std::chrono::milliseconds(interval_ms));
    auto self = shared_from_this();
    idle_timer_.async_wait([self](const asio::error_code& ec) {
        if (ec || self->state_ == State::kClosed) {
            return;
        }
        const uint64_t now = NowSteadyMs();
        if (now - self->last_recv_ms_ > self->idle_timeout_ms_) {
            LOG_INFO("Session " << self->id_ << " idle timeout ("
                     << (now - self->last_recv_ms_) << " ms)");
            self->CloseInStrand(CloseReason::kIdleTimeout);
            return;
        }
        self->ScheduleIdleCheck();
    });
}

void Session::CloseInStrand(CloseReason reason) {
    if (state_ == State::kClosed) {
        return;  // 幂等保护：只执行一次清理
    }
    state_ = State::kClosed;

    // 显式通知所属战斗房间该玩家已掉线（替代不可靠的 weak_ptr::lock() 检测）
    if (auto r = room_.lock()) {
        r->PushEvent(LeaveEvent{id_});
    }
    room_.reset();

    asio::error_code ec;
    idle_timer_.cancel();
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
    socket_.close(ec);

    write_queue_.clear();
    pending_bytes_ = 0;

    Metrics::Instance().OnDisconnect(reason);
    LOG_DEBUG("Session " << id_ << " closed, reason=" << CloseReasonToString(reason));

    if (on_close_) {
        // 移出回调避免重复触发，并通知 SessionManager 释放对本 Session 的强引用
        auto cb = std::move(on_close_);
        cb(id_, reason);
    }
}

}  // namespace bs
