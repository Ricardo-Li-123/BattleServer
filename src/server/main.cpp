// ==============================================================================
// main.cpp —— BattleServer 服务端程序入口
//
// 当前处于 Phase 1（基础骨架阶段）：仅验证程序可正确链接 Protobuf 与公共日志模块。
// 在 Phase 2~3 中，这里将扩展为：解析命令行参数 → 启动 TcpServer 与 RoomManager
// → 运行 Asio 多线程事件循环 → 监听 Ctrl+C 信号优雅退出。
// ==============================================================================

#include "common/Constants.h"
#include "common/Log.h"

#include "battle.pb.h"

int main() {
    // Protobuf 官方建议宏：检查编译时使用的头文件版本与运行时链接的库版本是否一致
    GOOGLE_PROTOBUF_VERIFY_VERSION;

    LOG_INFO("BattleServer v" << bs::kServerVersion
             << " | tick_rate=" << bs::kTickRate
             << "Hz | default_port=" << bs::kDefaultPort);

    // 释放 Protobuf 库内部申请的全局静态资源。
    // 这一步在 WSL 下用 LeakSanitizer / Valgrind 做内存泄漏检测时非常有用，
    // 能避免把 Protobuf 全局缓存误报成内存泄漏。
    google::protobuf::ShutdownProtobufLibrary();
    return 0;
}
