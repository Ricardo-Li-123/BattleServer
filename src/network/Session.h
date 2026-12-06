#pragma once

// ==============================================================================
// Session.h —— 单个客户端 TCP 会话管理
//
// 初学者导读：为什么 Session 要绑定到 strand？
//   服务端有多个 I/O 工作线程共同运行 io_context::run()。如果一个线程正在执行
//   DoWrite() 的发送回调（操作 write_queue_），同时另一个线程（例如房间线程）
//   调用 Send() 往 write_queue_ 里塞数据，就会发生多线程并发修改同一容器的崩溃！
//
//   Asio 的 strand 是一个“串行执行器”：
//   - Session 的 socket 和 timer 都构造在同一个 strand 上。
//   - 所有读写完成回调、超时回调都由 Asio 自动投递到该 strand 排队执行。
//   - 外部线程调用 Send() / Close() 时，通过 asio::post(strand, ...) 把任务丢进同一个队列。
//   结果：同一个 Session 的所有状态与缓冲区永远只会被“同一时刻的一个线程”访问，
//   彻底消除了 Session 内部的锁竞争！
// ==============================================================================

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>

#include <asio/ip/tcp.hpp>
#include <asio/steady_timer.hpp>

#include "common/Constants.h"
#include "common/Metrics.h"
#include "protocol/PacketCodec.h"

namespace bs {

class BattleRoom;

class Session : public std::enable_shared_from_this<Session> {
public:
    enum class State {
        kLobby,     // 在大厅（刚连上，未开始匹配）
        kMatching,  // 正在匹配队列中等待对手
        kInBattle,  // 已分配进战斗房间
        kClosed,    // 已关闭，等待析构释放
    };

    using PacketCallback = std::function<void(const std::shared_ptr<Session>&, const Packet&)>;
    using CloseCallback = std::function<void(uint32_t session_id, CloseReason reason)>;

    Session(uint32_t id,
            asio::ip::tcp::socket socket,
            PacketCallback on_packet,
            CloseCallback on_close,
            uint64_t idle_timeout_ms = kIdleTimeoutMs);

    ~Session() = default;

    // 禁止拷贝与移动（Session 由 shared_ptr 唯一托管）
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /// 启动异步读循环与心跳空闲检测定时器（投递到 strand 执行）
    void Start();

    /// 发送一个已编码的数据包（线程安全：可从任意线程调用）
    void Send(BufferPtr buf);

    /// 主动关闭连接（线程安全且幂等：多次调用只会执行一次关闭流程）
    void Close(CloseReason reason);

    /// 查询/修改会话状态（仅在 strand 回调中调用，如 MessageDispatcher）
    State GetState() const { return state_; }
    void SetState(State s) { state_ = s; }

    /// 绑定/解绑战斗房间（线程安全，内部 post 到 Session strand）
    void BindRoom(std::weak_ptr<BattleRoom> room);
    void UnbindRoom();
    std::weak_ptr<BattleRoom> GetRoom() const { return room_; }

    uint32_t Id() const { return id_; }

private:
    void DoRead();
    void OnRead(const asio::error_code& ec, size_t bytes_transferred);

    void SendInStrand(BufferPtr buf);
    void DoWrite();
    void OnWrite(const asio::error_code& ec, size_t bytes_transferred);

    void ScheduleIdleCheck();
    void CloseInStrand(CloseReason reason);

    uint32_t id_;
    asio::ip::tcp::socket socket_;
    asio::steady_timer idle_timer_;
    PacketCallback on_packet_;
    CloseCallback on_close_;
    uint64_t idle_timeout_ms_;

    State state_ = State::kLobby;
    std::weak_ptr<BattleRoom> room_;
    uint64_t last_recv_ms_ = 0;

    std::array<uint8_t, kReadBufferSize> read_buf_{};
    PacketDecoder decoder_;

    // 写队列：保证同一时刻只有一个 async_write 在进行（Asio 严禁并发 async_write）
    std::deque<BufferPtr> write_queue_;
    size_t pending_bytes_ = 0;
};

}  // namespace bs
