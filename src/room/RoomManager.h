#pragma once

// ==============================================================================
// RoomManager.h —— 全局匹配队列与战斗房间生命周期管理
//
// 初学者导读：
//   RoomManager 同样持有独立的 strand，所有公开方法（JoinMatch / CancelMatch /
//   OnSessionClosed / OnRoomFinished / StopAll）都通过 asio::post 投递到自己的
//   strand 上串行执行。
//   这样匹配队列 match_queue_ 与房间表 rooms_ 完全无需加锁，且能妥善处理
//   “玩家刚好取消匹配的同时另一位玩家凑满成团”之类的并发竞态。
// ==============================================================================

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>

#include <asio/io_context.hpp>
#include <asio/strand.hpp>

namespace bs {

class BattleRoom;
class Session;

class RoomManager {
public:
    explicit RoomManager(asio::io_context& io);
    ~RoomManager() = default;

    RoomManager(const RoomManager&) = delete;
    RoomManager& operator=(const RoomManager&) = delete;

    /// 将玩家加入匹配队列，满员时自动创建 BattleRoom 并下发 S2C_MATCH_SUCCESS
    void JoinMatch(std::shared_ptr<Session> session, std::string player_name);

    /// 取消匹配（仅当仍在匹配队列时生效；若已进房间则静默忽略）
    void CancelMatch(uint32_t session_id);

    /// 玩家连接关闭时调用：将其从匹配队列移除（防止匹配进幽灵房间）
    void OnSessionClosed(uint32_t session_id);

    /// 房间结算结束后调用：从房间表移除（延迟销毁，禁止房间在 OnTick 内自杀）
    void OnRoomFinished(uint32_t room_id);

    /// 停服时停止所有活跃房间并清空队列
    void StopAll();

private:
    struct MatchEntry {
        uint32_t session_id = 0;
        std::string player_name;
        std::weak_ptr<Session> session;
    };

    void TryCreateRooms();
    void RemoveFromQueue(uint32_t session_id);

    asio::io_context& io_;
    asio::strand<asio::io_context::executor_type> strand_;
    std::deque<MatchEntry> match_queue_;
    std::unordered_map<uint32_t, std::shared_ptr<BattleRoom>> rooms_;
    uint32_t next_room_id_ = 1;
};

}  // namespace bs
