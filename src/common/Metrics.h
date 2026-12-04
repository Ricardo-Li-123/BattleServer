#pragma once

// ==============================================================================
// Metrics.h —— 服务端运行指标统计（原子计数器 + Tick 耗时直方图）
//
// 初学者导读：
//   高并发服务器需要实时观察健康状况（当前多少连接、每秒收发多少包、每帧计算耗时）。
//   所有计数器均使用 std::atomic + memory_order_relaxed：
//   - 不加互斥锁，I/O 线程与逻辑线程高频累加时几乎没有性能损耗。
//   - relaxed 内存序只保证单个计数器的原子增减不丢失，不强制线程间可见顺序，
//     非常适合监控统计这类场景。
// ==============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace bs {

/// 连接关闭原因分类（用于排查断线问题，如超时、协议错误、发送队列溢出等）
enum class CloseReason : size_t {
    kPeerClosed = 0,     // 客户端正常关闭（EOF）
    kReadError = 1,      // Socket 读取出错
    kWriteError = 2,     // Socket 写入出错
    kIdleTimeout = 3,    // 超过 kIdleTimeoutMs 未收到任何数据包（心跳超时）
    kProtocolError = 4,  // 包头超长或 Protobuf 反序列化失败
    kSendOverflow = 5,   // 客户端接收太慢导致服务端写队列溢出（背压保护）
    kServerStop = 6,     // 服务端主动关服退出
    kCount
};

const char* CloseReasonToString(CloseReason reason);

class Metrics {
public:
    static Metrics& Instance();

    void OnConnect();
    void OnDisconnect(CloseReason reason);
    void OnPacketRecv(size_t bytes);
    void OnPacketSent(size_t bytes);

    // 预留给 Phase 3~5 的房间与 Tick 耗时统计接口
    void OnRoomCreated();
    void OnRoomFinished();
    void RecordTickUs(uint64_t us);
    void OnTickOverrun();

    int64_t CurrentConnections() const;
    uint64_t TotalConnections() const;
    int64_t CurrentRooms() const;
    uint64_t TotalMatches() const;
    uint64_t PacketsRecv() const;
    uint64_t PacketsSent() const;
    uint64_t BytesRecv() const;
    uint64_t BytesSent() const;
    uint64_t CloseCount(CloseReason reason) const;

    /// 生成一行状态摘要（供每 5 秒打印一次），并重置本窗口内的直方图计数
    std::string FormatSummaryAndResetWindow();

    /// 重置所有计数（仅用于单元测试）
    void ResetForTest();

private:
    Metrics() = default;

    std::atomic<int64_t> current_connections_{0};
    std::atomic<uint64_t> total_connections_{0};
    std::atomic<int64_t> current_rooms_{0};
    std::atomic<uint64_t> total_matches_{0};

    std::atomic<uint64_t> packets_recv_{0};
    std::atomic<uint64_t> packets_sent_{0};
    std::atomic<uint64_t> bytes_recv_{0};
    std::atomic<uint64_t> bytes_sent_{0};
    std::atomic<uint64_t> tick_overruns_{0};

    std::array<std::atomic<uint64_t>, static_cast<size_t>(CloseReason::kCount)> close_reasons_{};

    // Tick 耗时直方图：共 1000 个桶，每桶代表 10 微秒（覆盖 0 ~ 10ms），最后一桶统计 >= 10ms
    static constexpr size_t kHistBuckets = 1000;
    std::array<std::atomic<uint32_t>, kHistBuckets> tick_hist_{};
    std::atomic<uint64_t> tick_count_window_{0};
    std::atomic<uint64_t> tick_sum_us_window_{0};
    std::atomic<uint64_t> tick_max_us_window_{0};
};

}  // namespace bs
