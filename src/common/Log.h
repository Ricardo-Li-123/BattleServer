#pragma once

#include <sstream>
#include <string>
#include <string_view>

namespace bs {

enum class LogLevel {
    kDebug = 0,
    kInfo = 1,
    kWarn = 2,
    kError = 3,
};

class Logger {
public:
    static void SetLevel(LogLevel level);
    static LogLevel GetLevel();
    static bool SetLevelFromString(std::string_view level_str);
    static void Write(LogLevel level, const std::string& message);
};

}  // namespace bs

#define BS_LOG_IMPL(level, expr)                               \
    do {                                                       \
        if (static_cast<int>(level) >=                         \
            static_cast<int>(::bs::Logger::GetLevel())) {      \
            std::ostringstream bs_log_oss_;                    \
            bs_log_oss_ << expr;                               \
            ::bs::Logger::Write((level), bs_log_oss_.str());   \
        }                                                      \
    } while (false)

#define LOG_DEBUG(expr) BS_LOG_IMPL(::bs::LogLevel::kDebug, expr)
#define LOG_INFO(expr)  BS_LOG_IMPL(::bs::LogLevel::kInfo, expr)
#define LOG_WARN(expr)  BS_LOG_IMPL(::bs::LogLevel::kWarn, expr)
#define LOG_ERROR(expr) BS_LOG_IMPL(::bs::LogLevel::kError, expr)
