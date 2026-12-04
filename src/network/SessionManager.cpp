#include "network/SessionManager.h"

#include <vector>

#include "network/Session.h"

namespace bs {

void SessionManager::Add(const std::shared_ptr<Session>& session) {
    if (!session) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_[session->Id()] = session;
}

void SessionManager::Remove(uint32_t session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(session_id);
}

std::shared_ptr<Session> SessionManager::Find(uint32_t session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(session_id);
    return (it != sessions_.end()) ? it->second : nullptr;
}

void SessionManager::CloseAll() {
    // 重要并发技巧：先在锁内拷贝所有指针到局部 vector 并解锁，再逐个调用 Close()，
    // 防止 Close() 的回调反过来调用 Remove() 时尝试再次加锁导致死锁。
    std::vector<std::shared_ptr<Session>> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot.reserve(sessions_.size());
        for (const auto& kv : sessions_) {
            snapshot.push_back(kv.second);
        }
    }
    for (const auto& s : snapshot) {
        s->Close(CloseReason::kServerStop);
    }
}

size_t SessionManager::Count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

}  // namespace bs
