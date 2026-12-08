#include "protocol/BufferPool.h"

#include <algorithm>

namespace bs {

BufferPool& BufferPool::Instance() {
    static BufferPool instance;
    return instance;
}

BufferPool::~BufferPool() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (PooledBuffer* node : free_list_) {
        delete node;
    }
    free_list_.clear();
}

PooledBuffer* BufferPool::Acquire(size_t reserve_bytes) {
    PooledBuffer* node = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!free_list_.empty()) {
            node = free_list_.back();
            free_list_.pop_back();
        }
    }

    if (node != nullptr) {
        reuse_hits_.fetch_add(1, std::memory_order_relaxed);
    } else {
        heap_allocs_.fetch_add(1, std::memory_order_relaxed);
        node = new PooledBuffer();
        // 新节点按至少 256 字节起步，减少后续因小包变大而触发 realloc
        node->data.reserve(std::max<size_t>(reserve_bytes, 256));
    }

    node->data.resize(reserve_bytes);
    node->ref_count.store(1, std::memory_order_relaxed);
    return node;
}

void BufferPool::Release(PooledBuffer* node) {
    if (node == nullptr) {
        return;
    }
    if (node->data.capacity() > kMaxPooledCapacity) {
        delete node;
        return;
    }

    node->data.clear();  // 只清零 size，保留已分配的 capacity 下次直接复用！
    bool returned = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (free_list_.size() < kMaxPooledCount) {
            free_list_.push_back(node);
            returned = true;
        }
    }
    if (!returned) {
        delete node;
    }
}

size_t BufferPool::PooledCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return free_list_.size();
}

}  // namespace bs
