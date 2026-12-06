#pragma once

// ==============================================================================
// BattleRoom.h —— 独立战斗房间（绑定独立 strand 与 20Hz 固定帧率定时器）
//
// 初学者导读：
//   为什么每个房间都要有独立的 strand 和 steady_timer？
//   1. 房间隔离：1 号房间的战斗计算与 2 号房间完全无关，可以由 I/O 线程池里的不同
//      线程并行计算，充分利用多核 CPU。
//   2. 单房间串行：同一个房间内的所有 OnTick() 与 Stop() 都在它自己的 strand 上排队执行，
//      因此访问 BattleWorld 时不需要加任何互斥锁，彻底杜绝状态撕裂。
// ==============================================================================

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <asio/io_context.hpp>
#include <asio/steady_timer.hpp>
#include <asio/strand.hpp>

#include "battle/BattleWorld.h"
#include "common/SafeQueue.h"
#include "protocol/PacketCodec.h"
#include "room/RoomEvent.h"

namespace bs {

class Session;

struct RoomPlayerInit {
    uint32_t player_id = 0;
    std::string player_name;
    std::weak_ptr<Session> session;
};

class BattleRoom : public std::enable_shared_from_this<BattleRoom> {
public:
    using FinishCallback = std::function<void(uint32_t room_id)>;

    BattleRoom(uint32_t room_id,
               asio::io_context& io,
               const std::vector<RoomPlayerInit>& players,
               FinishCallback on_finish = nullptr);

    ~BattleRoom() = default;

    BattleRoom(const BattleRoom&) = delete;
    BattleRoom& operator=(const BattleRoom&) = delete;

    /// 启动 20Hz 主循环定时器（可从任意线程调用）
    void Start();

    /// 向房间投递玩家输入或离开事件（线程安全，可从任意 Session strand 调用）
    void PushEvent(RoomEvent ev);

    /// 停止房间主循环并解绑所有在线玩家（可从任意线程调用）
    void Stop();

    uint32_t Id() const { return room_id_; }
    const BattleWorld& World() const { return world_; }

private:
    void ScheduleNextTick();
    void OnTick();
    void StopInStrand();
    void Broadcast(const BufferPtr& buf);

    uint32_t room_id_;
    asio::strand<asio::io_context::executor_type> strand_;
    asio::steady_timer timer_;
    std::chrono::steady_clock::time_point next_tick_time_{};
    bool finished_ = false;

    SafeQueue<RoomEvent> events_;
    BattleWorld world_;
    // 房间只持有 Session 的弱引用（weak_ptr），避免循环引用；
    // 真正判定掉线依靠 Session::Close 投递的 LeaveEvent，而非 lock() 失败。
    std::unordered_map<uint32_t, std::weak_ptr<Session>> players_;
    FinishCallback on_finish_;
};

}  // namespace bs
