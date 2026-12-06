#pragma once

// ==============================================================================
// RoomEvent.h —— 从网络层投递到战斗房间的事件类型
//
// 初学者导读：
//   网络线程（Session strand）收到玩家操作或检测到玩家掉线时，不能直接修改
//   BattleWorld 的数据，而是把事件封装成 RoomEvent，丢进房间的 SafeQueue。
//   std::variant 是 C++17 的“类型安全联合体”，一个 RoomEvent 对象要么装了一个
//   InputEvent，要么装了一个 LeaveEvent。
// ==============================================================================

#include <cstdint>
#include <variant>

#include "battle/Entity.h"

namespace bs {

struct InputEvent {
    uint32_t player_id = 0;
    PlayerInput input;
};

struct LeaveEvent {
    uint32_t player_id = 0;
};

using RoomEvent = std::variant<InputEvent, LeaveEvent>;

}  // namespace bs
