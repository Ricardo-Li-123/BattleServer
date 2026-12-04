#include "common/Log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>

namespace bs {

namespace {

// 使用 std::atomic 存储日志级别：
// 每次调用 LOG_* 宏都会读取它，用原子变量可以在不加锁的情况下安全地多线程读写。
std::atomic<int> g_log_level{static_cast<int>(LogLevel::kInfo)};

// 互斥锁：保证同一时刻只有一个线程能往 stdout / stderr 写入，防止多行日志交错乱码。
std::mutex g_log_mutex;

const char* LevelTag(LogLevel level) {
    switch (level) {
        case LogLevel::kDebug: return "DEBUG";
        case LogLevel::kInfo:  return "INFO ";
        case LogLevel::kWarn:  return "WARN ";
        case LogLevel::kError: return "ERROR";
    }
    return "INFO ";
}

}  // namespace

void Logger::SetLevel(LogLevel level) {
    g_log_level.store(static_cast<int>(level), std::memory_order_relaxed);
}

LogLevel Logger::GetLevel() {
    return static_cast<LogLevel>(g_log_level.load(std::memory_order_relaxed));
}

bool Logger::SetLevelFromString(std::string_view level_str) {
    if (level_str == "debug") {
        SetLevel(LogLevel::kDebug);
        return true;
    }
    if (level_str == "info") {
        SetLevel(LogLevel::kInfo);
        return true;
    }
    if (level_str == "warn") {
        SetLevel(LogLevel::kWarn);
        return true;
    }
    if (level_str == "error") {
        SetLevel(LogLevel::kError);
        return true;
    }
    return false;
}

void Logger::Write(LogLevel level, const std::string& message) {
    // 1. 获取当前本地时间与毫秒数（时间戳格式化在锁外完成，缩短持锁时间）
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) %
              1000;
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};

    // 标准库的 std::localtime 返回静态指针，多线程不安全；
    // Windows 使用 localtime_s，Linux/POSIX 使用 localtime_r，将结果写入各自的栈变量 tm_buf。
#ifdef _WIN32
    localtime_s(&tm_buf, &tt);
#else
    localtime_r(&tt, &tm_buf);
#endif

    char time_str[32];
    std::snprintf(time_str, sizeof(time_str), "%02d:%02d:%02d.%03d",
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                  static_cast<int>(ms.count()));

    // 2. 加锁输出：格式为 [时间][级别][线程ID] 消息内容
    // std::lock_guard 在作用域结束时自动解锁（RAII），即使中途发生异常也不会死锁。
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::ostream& os = (level >= LogLevel::kWarn) ? std::cerr : std::cout;
    os << '[' << time_str << "][" << LevelTag(level) << "][T"
       << std::this_thread::get_id() << "] " << message << '\n';
}

}  // namespace bs
