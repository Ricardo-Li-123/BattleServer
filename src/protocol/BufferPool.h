#pragma once

// ==============================================================================
// BufferPool.h —— 线程安全的零分配网络发送缓冲池 + 侵入式引用计数指针
//
// 初学者导读：为什么不用 std::shared_ptr<std::vector<uint8_t>> 了？
//   1. 原版每次调用 std::make_shared<Buffer>(len) 都要向系统堆 malloc 一次，
//      并在所有玩家发送完后 free 一次；500 并发下每 10 分钟高达 600 万次堆操作！
//   2. 即便用 std::shared_ptr 的自定义删除器，shared_ptr 本身还是会分配一个
//      24 字节的控制块（Control Block）。
//
//   本模块采用“侵入式引用计数 + 全局线程安全池”：
//   - 把原子引用计数 ref_count 直接嵌在 PooledBuffer 结构体里面，消灭控制块分配。
//   - BufferPtr 行为与 std::shared_ptr<const Buffer> 完全一致：拷贝时原子 +1，
//     最后一个持有者（通常是最后一个 Session::OnWrite 回调）析构时原子 -1 归零，
//     自动把整块 vector（连同已分配好的 capacity！）归还到 BufferPool 中复用！
// ==============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace bs {

using Buffer = std::vector<uint8_t>;

struct PooledBuffer {
    std::atomic<uint32_t> ref_count{0};
    Buffer data;
};

class BufferPool {
public:
    static BufferPool& Instance();

    /// 池中最多缓存的空闲缓冲数量（防止突发流量后长期占用过多内存）
    static constexpr size_t kMaxPooledCount = 4096;
    /// 超过该容量的超大缓冲不回池（直接释放），避免单个 64KB 缓冲长期滞留池中
    static constexpr size_t kMaxPooledCapacity = 8192;

    ~BufferPool();

    /// 从池中取出一个至少预留 reserve_bytes 容量的缓冲（初始 ref_count = 1）
    PooledBuffer* Acquire(size_t reserve_bytes);

    /// 当 ref_count 归零时由 BufferPtr 自动调用：清空内容但保留 capacity 归还池中
    void Release(PooledBuffer* node);

    size_t PooledCount() const;
    uint64_t ReuseHits() const { return reuse_hits_.load(std::memory_order_relaxed); }
    uint64_t HeapAllocs() const { return heap_allocs_.load(std::memory_order_relaxed); }

private:
    BufferPool() = default;

    mutable std::mutex mutex_;
    std::vector<PooledBuffer*> free_list_;
    std::atomic<uint64_t> reuse_hits_{0};
    std::atomic<uint64_t> heap_allocs_{0};
};

/// 侵入式引用计数智能指针（零控制块分配，接口兼容 std::shared_ptr<const Buffer>）
class BufferPtr {
public:
    BufferPtr() = default;
    BufferPtr(std::nullptr_t) noexcept {}

    /// 接管一个刚从 BufferPool::Acquire() 获取的节点（ref_count 已经为 1）
    explicit BufferPtr(PooledBuffer* node) noexcept : node_(node) {}

    BufferPtr(const BufferPtr& other) noexcept : node_(other.node_) {
        if (node_ != nullptr) {
            node_->ref_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    BufferPtr(BufferPtr&& other) noexcept : node_(other.node_) {
        other.node_ = nullptr;
    }

    ~BufferPtr() { Reset(); }

    BufferPtr& operator=(const BufferPtr& other) noexcept {
        if (this != &other) {
            if (other.node_ != nullptr) {
                other.node_->ref_count.fetch_add(1, std::memory_order_relaxed);
            }
            Reset();
            node_ = other.node_;
        }
        return *this;
    }

    BufferPtr& operator=(BufferPtr&& other) noexcept {
        if (this != &other) {
            Reset();
            node_ = other.node_;
            other.node_ = nullptr;
        }
        return *this;
    }

    BufferPtr& operator=(std::nullptr_t) noexcept {
        Reset();
        return *this;
    }

    void Reset() noexcept {
        if (node_ != nullptr) {
            // acq_rel 保证释放前的写操作对最后一个执行 delete/归还 的线程可见（TSan 必需）
            if (node_->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                BufferPool::Instance().Release(node_);
            }
            node_ = nullptr;
        }
    }

    const Buffer* get() const noexcept { return node_ ? &node_->data : nullptr; }
    const Buffer* operator->() const noexcept { return &node_->data; }
    const Buffer& operator*() const noexcept { return node_->data; }

    explicit operator bool() const noexcept { return node_ != nullptr; }
    bool operator==(std::nullptr_t) const noexcept { return node_ == nullptr; }
    bool operator!=(std::nullptr_t) const noexcept { return node_ != nullptr; }

private:
    PooledBuffer* node_ = nullptr;
};

}  // namespace bs
