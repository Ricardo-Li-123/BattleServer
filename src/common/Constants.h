#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace bs {

// 版本信息
inline constexpr const char* kServerVersion = "0.1.0";

// 网络与协议参数
inline constexpr uint16_t kDefaultPort = 9000;
inline constexpr size_t kPacketHeaderSize = 6;       // 4 bytes body_len + 2 bytes msg_id
inline constexpr uint32_t kMaxBodyLen = 65536;       // 64 KiB
inline constexpr size_t kReadBufferSize = 4096;
inline constexpr size_t kMaxPendingPackets = 256;
inline constexpr size_t kMaxPendingBytes = 1024 * 1024;  // 1 MiB
inline constexpr uint64_t kHeartbeatIntervalMs = 2000;
inline constexpr uint64_t kIdleTimeoutMs = 10000;

// 房间与匹配参数
inline constexpr uint32_t kPlayersPerRoom = 2;
inline constexpr size_t kMaxRooms = 1000;
inline constexpr uint64_t kMaxMatchTicks = 3600;     // 3 分钟 (20Hz * 180s)
inline constexpr uint32_t kMetricsIntervalSec = 5;

// 战斗物理与模拟参数
inline constexpr uint32_t kTickRate = 20;
inline constexpr float kDt = 1.0f / static_cast<float>(kTickRate);  // 0.05f
inline constexpr auto kTickInterval = std::chrono::milliseconds(1000 / kTickRate);

inline constexpr float kMapW = 100.0f;
inline constexpr float kMapH = 100.0f;
inline constexpr float kSpawnRadius = 25.0f;

inline constexpr int32_t kPlayerHp = 100;
inline constexpr float kPlayerRadius = 0.5f;
inline constexpr float kPlayerSpeed = 6.0f;
inline constexpr uint32_t kFireCooldownTicks = 8;    // 0.4s @ 20Hz

inline constexpr float kBulletSpeed = 18.0f;
inline constexpr float kBulletRadius = 0.15f;
inline constexpr uint32_t kBulletTtlTicks = 60;      // 3.0s @ 20Hz
inline constexpr int32_t kBulletDamage = 20;

inline constexpr size_t kInputBufferMax = 4;

}  // namespace bs
