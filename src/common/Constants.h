#pragma once

// ==============================================================================
// Constants.h —— 全服统一配置常量
//
// 把端口、帧率、地图尺寸、血量/伤害等魔法数字集中管理，避免散落在各业务文件里。
// 后续如果需要改成读取 JSON/YAML 配置文件，也只需要从这里扩展。
// ==============================================================================

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace bs {

// 版本信息
inline constexpr const char* kServerVersion = "0.1.0";

// -------------------- 网络与协议参数 --------------------
inline constexpr uint16_t kDefaultPort = 9000;
inline constexpr size_t kPacketHeaderSize = 6;           // 帧头固定 6 字节：4B body_len + 2B msg_id
inline constexpr uint32_t kMaxBodyLen = 65536;           // 单包最大负载 64 KiB，防恶意超大包耗尽内存
inline constexpr size_t kReadBufferSize = 4096;          // 单次异步读 Socket 的临时缓冲大小
inline constexpr size_t kMaxPendingPackets = 256;        // 单连接写队列最大积压包数（背压保护）
inline constexpr size_t kMaxPendingBytes = 1024 * 1024;  // 单连接写队列最大积压字节数（1 MiB）
inline constexpr uint64_t kHeartbeatIntervalMs = 2000;   // 客户端建议心跳间隔：2 秒
inline constexpr uint64_t kIdleTimeoutMs = 10000;        // 服务端空闲超时：10 秒无任何包则踢下线

// -------------------- 房间与匹配参数 --------------------
inline constexpr uint32_t kPlayersPerRoom = 2;           // 默认 1v1 对战（2 人成团）
inline constexpr size_t kMaxRooms = 1000;                // 服务端允许的最大并发房间数
inline constexpr uint64_t kMaxMatchTicks = 3600;         // 单局最长 3 分钟（20Hz * 180s = 3600 Tick）
inline constexpr uint32_t kMetricsIntervalSec = 5;       // 监控指标日志打印周期：5 秒

// -------------------- 战斗物理与模拟参数 --------------------
inline constexpr uint32_t kTickRate = 20;                // 服务端逻辑帧率：20Hz
inline constexpr float kDt = 1.0f / static_cast<float>(kTickRate);  // 固定时间步长 0.05 秒
inline constexpr auto kTickInterval = std::chrono::milliseconds(1000 / kTickRate);  // 50ms

inline constexpr float kMapW = 100.0f;                   // 地图宽度 [0, 100]
inline constexpr float kMapH = 100.0f;                   // 地图高度 [0, 100]
inline constexpr float kSpawnRadius = 25.0f;             // 出生点距地图中心的半径

inline constexpr int32_t kPlayerHp = 100;                // 玩家初始血量
inline constexpr float kPlayerRadius = 0.5f;             // 玩家圆形碰撞半径
inline constexpr float kPlayerSpeed = 6.0f;              // 玩家移动速度（单位/秒），每 Tick 移动 0.3
// 用 Tick 整数而不是 float 累加计时，可彻底避免浮点精度累积误差
inline constexpr uint32_t kFireCooldownTicks = 8;        // 射击冷却 8 Tick = 0.4 秒

inline constexpr float kBulletSpeed = 18.0f;             // 子弹速度 18/s，每 Tick 飞 0.9
                                                         // 0.9 < 2*(0.5+0.15)=1.3，保证不会“穿墙/穿透”玩家
inline constexpr float kBulletRadius = 0.15f;            // 子弹碰撞半径
inline constexpr uint32_t kBulletTtlTicks = 60;          // 子弹最大存活 60 Tick = 3.0 秒
inline constexpr int32_t kBulletDamage = 20;             // 单发伤害（5 发击杀满血玩家）

inline constexpr size_t kInputBufferMax = 4;             // 单个玩家最多缓存 4 帧未消费输入（限制最大操作延迟）

}  // namespace bs
