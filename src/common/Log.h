#pragma once

// ==============================================================================
// Log.h —— 线程安全的轻量级日志模块
//
// 初学者导读：
//   游戏服务器是多线程运行的，如果多个线程同时调用 std::cout << ...，
//   输出的字符会混在一起（例如两行字交叉打印）。本模块提供：
//   1. 线程安全保护：真正输出时加互斥锁，保证每次打印完整一行。
//   2. 级别过滤：可通过命令行调整日志级别（debug/info/warn/error）。
//   3. 惰性求值宏：先判断级别，级别不够时根本不执行字符串拼接，节省性能。
// ==============================================================================

#include <sstream>
#include <string>
#include <string_view>

namespace bs {

enum class LogLevel {
    kDebug = 0,  // 调试细节（高频信息，压测时通常关闭）
    kInfo = 1,   // 常规运行状态（启动、匹配、房间创建/销毁等）
    kWarn = 2,   // 可恢复异常（未知消息号、帧超时等）
    kError = 3,  // 严重错误（序列化失败、监听端口失败等）
};

class Logger {
public:
    static void SetLevel(LogLevel level);
    static LogLevel GetLevel();
    static bool SetLevelFromString(std::string_view level_str);
    static void Write(LogLevel level, const std::string& message);
};

}  // namespace bs

// 宏定义小技巧：
// 1. 用 do { ... } while (false) 包裹，这样在 if (...) LOG_INFO(...); else ... 时不会语法出错。
// 2. 先通过 Logger::GetLevel() 检查级别，只有需要打印时才构造 std::ostringstream 拼接文本。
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
