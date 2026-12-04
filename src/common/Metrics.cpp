#include "common/Metrics.h"

#include <algorithm>
#include <sstream>

namespace bs {

const char* CloseReasonToString(CloseReason reason) {
    switch (reason) {
        case CloseReason::kPeerClosed:    return "peer_closed";
        case CloseReason::kReadError:     return "read_error";
        case CloseReason::kWriteError:    return "write_error";
        case CloseReason::kIdleTimeout:   return "idle_timeout";
        case CloseReason::kProtocolError: return "protocol_error";
        case CloseReason::kSendOverflow:  return "send_overflow";
        case CloseReason::kServerStop:    return "server_stop";
        case CloseReason::kCount:         break;
    }
    return "unknown";
}

Metrics& Metrics::Instance() {
    static Metrics instance;
    return instance;
}

void Metrics::OnConnect() {
    current_connections_.fetch_add(1, std::memory_order_relaxed);
    total_connections_.fetch_add(1, std::memory_order_relaxed);
}

void Metrics::OnDisconnect(CloseReason reason) {
    current_connections_.fetch_sub(1, std::memory_order_relaxed);
    const auto idx = static_cast<size_t>(reason);
    if (idx < close_reasons_.size()) {
        close_reasons_[idx].fetch_add(1, std::memory_order_relaxed);
    }
}

void Metrics::OnPacketRecv(size_t bytes) {
    packets_recv_.fetch_add(1, std::memory_order_relaxed);
    bytes_recv_.fetch_add(bytes, std::memory_order_relaxed);
}

void Metrics::OnPacketSent(size_t bytes) {
    packets_sent_.fetch_add(1, std::memory_order_relaxed);
    bytes_sent_.fetch_add(bytes, std::memory_order_relaxed);
}

void Metrics::OnRoomCreated() {
    current_rooms_.fetch_add(1, std::memory_order_relaxed);
}

void Metrics::OnRoomFinished() {
    current_rooms_.fetch_sub(1, std::memory_order_relaxed);
    total_matches_.fetch_add(1, std::memory_order_relaxed);
}

void Metrics::RecordTickUs(uint64_t us) {
    tick_count_window_.fetch_add(1, std::memory_order_relaxed);
    tick_sum_us_window_.fetch_add(us, std::memory_order_relaxed);

    // CAS 循环更新窗口最大耗时
    uint64_t prev = tick_max_us_window_.load(std::memory_order_relaxed);
    while (us > prev &&
           !tick_max_us_window_.compare_exchange_weak(
               prev, us, std::memory_order_relaxed)) {
    }

    const size_t bucket = std::min<size_t>(us / 10, kHistBuckets - 1);
    tick_hist_[bucket].fetch_add(1, std::memory_order_relaxed);
}

void Metrics::OnTickOverrun() {
    tick_overruns_.fetch_add(1, std::memory_order_relaxed);
}

int64_t Metrics::CurrentConnections() const {
    return current_connections_.load(std::memory_order_relaxed);
}

uint64_t Metrics::TotalConnections() const {
    return total_connections_.load(std::memory_order_relaxed);
}

int64_t Metrics::CurrentRooms() const {
    return current_rooms_.load(std::memory_order_relaxed);
}

uint64_t Metrics::TotalMatches() const {
    return total_matches_.load(std::memory_order_relaxed);
}

uint64_t Metrics::PacketsRecv() const {
    return packets_recv_.load(std::memory_order_relaxed);
}

uint64_t Metrics::PacketsSent() const {
    return packets_sent_.load(std::memory_order_relaxed);
}

uint64_t Metrics::BytesRecv() const {
    return bytes_recv_.load(std::memory_order_relaxed);
}

uint64_t Metrics::BytesSent() const {
    return bytes_sent_.load(std::memory_order_relaxed);
}

uint64_t Metrics::CloseCount(CloseReason reason) const {
    const auto idx = static_cast<size_t>(reason);
    if (idx >= close_reasons_.size()) {
        return 0;
    }
    return close_reasons_[idx].load(std::memory_order_relaxed);
}

std::string Metrics::FormatSummaryAndResetWindow() {
    std::ostringstream oss;
    oss << "[Metrics] conn=" << CurrentConnections()
        << " (total=" << TotalConnections() << ")"
        << " | rooms=" << CurrentRooms()
        << " (matches=" << TotalMatches() << ")"
        << " | recv=" << PacketsRecv() << "pkt/" << BytesRecv() << "B"
        << " | sent=" << PacketsSent() << "pkt/" << BytesSent() << "B";

    const uint64_t ticks = tick_count_window_.exchange(0, std::memory_order_relaxed);
    const uint64_t sum_us = tick_sum_us_window_.exchange(0, std::memory_order_relaxed);
    const uint64_t max_us = tick_max_us_window_.exchange(0, std::memory_order_relaxed);

    if (ticks > 0) {
        // 计算 P99 分位数：累计直方图桶直到覆盖 99% 的采样
        uint64_t target_p99 = (ticks * 99 + 99) / 100;
        uint64_t acc = 0;
        uint64_t p99_us = 0;
        for (size_t i = 0; i < kHistBuckets; ++i) {
            const uint32_t c = tick_hist_[i].exchange(0, std::memory_order_relaxed);
            acc += c;
            if (p99_us == 0 && acc >= target_p99) {
                p99_us = static_cast<uint64_t>(i + 1) * 10;
            }
        }
        const double avg_ms = static_cast<double>(sum_us) / static_cast<double>(ticks) / 1000.0;
        const double p99_ms = static_cast<double>(p99_us) / 1000.0;
        const double max_ms = static_cast<double>(max_us) / 1000.0;
        oss << " | tick(avg=" << avg_ms << "ms, p99=" << p99_ms
            << "ms, max=" << max_ms << "ms, overrun="
            << tick_overruns_.load(std::memory_order_relaxed) << ")";
    } else {
        for (auto& b : tick_hist_) {
            b.store(0, std::memory_order_relaxed);
        }
    }

    return oss.str();
}

void Metrics::ResetForTest() {
    current_connections_.store(0, std::memory_order_relaxed);
    total_connections_.store(0, std::memory_order_relaxed);
    current_rooms_.store(0, std::memory_order_relaxed);
    total_matches_.store(0, std::memory_order_relaxed);
    packets_recv_.store(0, std::memory_order_relaxed);
    packets_sent_.store(0, std::memory_order_relaxed);
    bytes_recv_.store(0, std::memory_order_relaxed);
    bytes_sent_.store(0, std::memory_order_relaxed);
    tick_overruns_.store(0, std::memory_order_relaxed);
    for (auto& c : close_reasons_) {
        c.store(0, std::memory_order_relaxed);
    }
    for (auto& b : tick_hist_) {
        b.store(0, std::memory_order_relaxed);
    }
    tick_count_window_.store(0, std::memory_order_relaxed);
    tick_sum_us_window_.store(0, std::memory_order_relaxed);
    tick_max_us_window_.store(0, std::memory_order_relaxed);
}

}  // namespace bs
