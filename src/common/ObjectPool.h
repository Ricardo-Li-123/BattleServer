#pragma once

// ==============================================================================
// ObjectPool.h —— 通用单线程对象池（Chunked Arena + FreeList）
//
// 初学者导读：为什么游戏服务端需要 ObjectPool？
//   在高频战斗中，子弹等实体每秒会创建和销毁成百上千次。
//   如果每次都直接 new / delete：
//     1. 每次都要向操作系统的通用堆分配器申请/释放内存，开销大；
//     2. 频繁分配释放不同大小的对象会产生“内存碎片”，降低 CPU 缓存命中率。
//
//   ObjectPool 的优化原理：
//     1. Chunk 块式预分配：每次向堆一次性申请一大块连续内存（如 64 个对象），
//        把所有新对象的地址串进空闲链表 free_list_；
//     2. O(1) 借用与归还：Acquire() 直接从 free_list_ 弹出一个地址，原位构造；
//        Release() 只析构对象并把地址插回 free_list_，并不把内存还给系统；
//     3. 下次再创建时直接复用刚才归还的同一块内存，真正做到零堆分配！
//
//   注意：本类为非线程安全版本，专供单线程或绑定了 strand 的对象（如 BattleWorld）
//   内部使用，从而省去加锁开销。
// ==============================================================================

#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace bs {

template <typename T, size_t ChunkSize = 64>
class ObjectPool {
    static_assert(ChunkSize > 0, "ChunkSize must be positive");

public:
    explicit ObjectPool(bool preallocate = true) {
        if (preallocate) {
            AllocateChunk();
        }
    }

    ~ObjectPool() {
        // 析构时释放整块内存即可（使用前确保所有借出的对象已通过 Release 归还，
        // 或 T 为平凡析构类型；对于非平凡析构对象，在 Clear/析构前应先归还）。
        assert(in_use_count_ == 0 && "ObjectPool destroyed with objects still in use");
        for (Slot* chunk : chunks_) {
            ::operator delete[](chunk);
        }
        chunks_.clear();
        free_list_.clear();
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    /// 从池中借用一个对象并原地构造（placement new），耗时 O(1)
    template <typename... Args>
    T* Acquire(Args&&... args) {
        if (free_list_.empty()) {
            AllocateChunk();
        }
        Slot* slot = free_list_.back();
        free_list_.pop_back();
        ++in_use_count_;
        return new (slot->storage) T(std::forward<Args>(args)...);
    }

    /// 归还对象到池中：只调用析构函数，不释放底层内存，耗时 O(1)
    void Release(T* ptr) {
        if (ptr == nullptr) {
            return;
        }
        ptr->~T();
        // 因为 storage 是 Slot 的首个成员（且按 alignof(T) 对齐），地址可直接回退为 Slot*
        Slot* slot = reinterpret_cast<Slot*>(ptr);
        free_list_.push_back(slot);
        assert(in_use_count_ > 0);
        --in_use_count_;
    }

    size_t InUseCount() const { return in_use_count_; }
    size_t FreeCount() const { return free_list_.size(); }
    size_t Capacity() const { return chunks_.size() * ChunkSize; }

private:
    struct Slot {
        alignas(T) unsigned char storage[sizeof(T)];
    };

    void AllocateChunk() {
        Slot* chunk = static_cast<Slot*>(::operator new[](sizeof(Slot) * ChunkSize));
        chunks_.push_back(chunk);
        free_list_.reserve(free_list_.size() + ChunkSize);
        // 逆序压栈，使首次连续 Acquire() 返回的地址按内存低→高顺序递增，缓存更友好
        for (size_t i = ChunkSize; i > 0; --i) {
            free_list_.push_back(&chunk[i - 1]);
        }
    }

    std::vector<Slot*> chunks_;
    std::vector<Slot*> free_list_;
    size_t in_use_count_ = 0;
};

}  // namespace bs
