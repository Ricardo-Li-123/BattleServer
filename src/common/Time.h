#pragma once

// ==============================================================================
// Time.h —— 时间戳辅助函数
//
// 初学者注意两种时钟的区别：
//   1. system_clock：挂钟时间（会受系统校时、NTP 同步影响而跳变），适合打印日志和对外时间戳。
//   2. steady_clock：单调递增时钟（永不倒退），适合计算耗时、心跳超时和游戏 Tick 定时器。
// ==============================================================================

#include <chrono>
#include <cstdint>

namespace bs {

/// 返回系统当前 Unix 毫秒时间戳（可用于心跳回包等对外时间戳）。
inline uint64_t NowUnixMs() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

/// 返回单调时钟毫秒计数（用于超时检测与耗时计算，不受系统时间修改影响）。
inline uint64_t NowSteadyMs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

}  // namespace bs
