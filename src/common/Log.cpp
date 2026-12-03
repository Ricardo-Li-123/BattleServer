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

std::atomic<int> g_log_level{static_cast<int>(LogLevel::kInfo)};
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
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) %
              1000;
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &tt);
#else
    localtime_r(&tt, &tm_buf);
#endif

    char time_str[32];
    std::snprintf(time_str, sizeof(time_str), "%02d:%02d:%02d.%03d",
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                  static_cast<int>(ms.count()));

    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::ostream& os = (level >= LogLevel::kWarn) ? std::cerr : std::cout;
    os << '[' << time_str << "][" << LevelTag(level) << "][T"
       << std::this_thread::get_id() << "] " << message << '\n';
}

}  // namespace bs
