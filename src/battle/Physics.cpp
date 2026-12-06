#include "battle/Physics.h"

#include <algorithm>
#include <cmath>

#include "common/Constants.h"

namespace bs {

bool IsFinite(float v) {
    return std::isfinite(v);
}

bool IsFinite(Vec2 v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
}

float LengthSq(Vec2 v) {
    return v.x * v.x + v.y * v.y;
}

float Length(Vec2 v) {
    return std::sqrt(LengthSq(v));
}

float DistSq(Vec2 a, Vec2 b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return dx * dx + dy * dy;
}

Vec2 Normalize(Vec2 v) {
    const float len_sq = LengthSq(v);
    if (len_sq < 1e-8f) {
        return {0.0f, 0.0f};
    }
    const float inv_len = 1.0f / std::sqrt(len_sq);
    return {v.x * inv_len, v.y * inv_len};
}

bool SanitizeInput(PlayerInput& in, Vec2 fallback_aim) {
    // NaN 能绕过普通的 `len > 1.0f` 比较（NaN 与任何数比较都是 false），必须最先过滤！
    if (!IsFinite(in.move_dir) || !IsFinite(in.aim_dir)) {
        return false;
    }

    // 移动方向模长超过 1.0 时强行拉回单位圆内，允许摇杆半推（< 1.0），禁止超速（> 1.0）
    const float move_len_sq = LengthSq(in.move_dir);
    if (move_len_sq > 1.0f) {
        const float inv = 1.0f / std::sqrt(move_len_sq);
        in.move_dir.x *= inv;
        in.move_dir.y *= inv;
    }

    // 瞄准方向必须为单位向量；若客户端传零向量，则保留上一次的有效朝向
    if (LengthSq(in.aim_dir) < 1e-8f) {
        in.aim_dir = (LengthSq(fallback_aim) >= 1e-8f)
                         ? Normalize(fallback_aim)
                         : Vec2{1.0f, 0.0f};
    } else {
        in.aim_dir = Normalize(in.aim_dir);
    }

    return true;
}

Vec2 ClampToMap(Vec2 pos, float radius) {
    pos.x = std::clamp(pos.x, radius, kMapW - radius);
    pos.y = std::clamp(pos.y, radius, kMapH - radius);
    return pos;
}

bool CircleIntersect(Vec2 a, float ra, Vec2 b, float rb) {
    const float r = ra + rb;
    return DistSq(a, b) <= r * r;
}

}  // namespace bs
