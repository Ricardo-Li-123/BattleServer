#pragma once

// ==============================================================================
// SafeQueue.h —— 线程安全队列（生产者-消费者模型）
//
// 初学者导读：
//   为什么需要 SafeQueue？
//   在游戏服务端中，网络 I/O 线程收到玩家操作后，不能直接修改战斗房间的内存状态
//   （否则会与房间定时器的逻辑线程产生数据竞争）。于是网络线程把指令 Push 到
//   SafeQueue，房间线程每 50ms 用 SwapAll() 一次性把所有指令取走。
//
//   为什么用 SwapAll() 而不是每次 Pop 一条？
//   SwapAll() 只需要加锁一次，把内部 std::vector 与一个空 vector 交换指针
//   （O(1) 常数时间，几乎零拷贝），然后立刻解锁！房间线程拿到局部 vector 后，
//   可以慢慢在无锁状态下遍历处理，极大降低了线程间的锁竞争。
// ==============================================================================

#include <cstddef>
#include <mutex>
#include <utility>
#include <vector>

namespace bs {

template <typename T>
class SafeQueue {
public:
    /// 将元素移入队列尾部（线程安全，可由多个生产者并发调用）
    void Push(T item) {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(item));
    }

    /// 一次性交换取出队列中的全部元素，原队列变为空（O(1) 复杂度）
    std::vector<T> SwapAll() {
        std::vector<T> out;
        std::lock_guard<std::mutex> lock(mutex_);
        out.swap(queue_);
        return out;
    }

    /// 返回当前队列中积压的元素个数
    size_t Size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    mutable std::mutex mutex_;
    std::vector<T> queue_;
};

}  // namespace bs
