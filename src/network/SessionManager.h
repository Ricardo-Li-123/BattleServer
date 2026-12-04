#pragma once

// ==============================================================================
// SessionManager.h —— 全局会话注册表（唯一持有 Session shared_ptr 的所有者）
//
// 初学者导读：
//   为什么需要 SessionManager？
//   1. 统一管理在线连接数，关服时可以一键遍历所有 Session 优雅关闭。
//   2. 明确对象所有权：TcpServer accept 新连接后交给 SessionManager 保存；
//      连接关闭时从 SessionManager 移除，等异步回调全部结束后 Session 自动析构，
//      不会出现内存泄漏或悬空指针。
// ==============================================================================

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace bs {

class Session;

class SessionManager {
public:
    void Add(const std::shared_ptr<Session>& session);
    void Remove(uint32_t session_id);
    std::shared_ptr<Session> Find(uint32_t session_id) const;
    void CloseAll();
    size_t Count() const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<uint32_t, std::shared_ptr<Session>> sessions_;
};

}  // namespace bs
