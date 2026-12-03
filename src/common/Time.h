#pragma once

#include <chrono>
#include <cstdint>

namespace bs {

/// 返回系统当前 Unix 毫秒时间戳（用于心跳回包等对外时间戳）。
inline uint64_t NowUnixMs() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

/// 返回单调时钟毫秒计数（用于超时检测与耗时计算）。
inline uint64_t NowSteadyMs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

}  // namespace bs
