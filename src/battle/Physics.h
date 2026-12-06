#pragma once

// ==============================================================================
// Physics.h —— 无状态二维物理与输入校验工具函数
// ==============================================================================

#include "battle/Entity.h"

namespace bs {

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 v, float s) { return {v.x * s, v.y * s}; }

/// 检查浮点数与向量是否为有限值（过滤 NaN 和 Inf，防止恶意畸形包破坏物理计算）
bool IsFinite(float v);
bool IsFinite(Vec2 v);

float LengthSq(Vec2 v);
float Length(Vec2 v);
float DistSq(Vec2 a, Vec2 b);

/// 归一化向量；若长度过小（< 1e-4）则返回零向量，避免除以 0
Vec2 Normalize(Vec2 v);

/// 清洗玩家输入（防作弊 + 容错）：
///   1. 含 NaN/Inf 直接返回 false 丢弃整条输入；
///   2. |move_dir| > 1 时强制归一化，防止客户端发超大向量实现“加速外挂”；
///   3. |aim_dir| 过小时沿用 fallback_aim，否则归一化为单位向量。
bool SanitizeInput(PlayerInput& in, Vec2 fallback_aim);

/// 将圆形实体坐标钳制在地图边界 [radius, map_size - radius] 内
Vec2 ClampToMap(Vec2 pos, float radius);

/// 判断两个圆是否相交（使用距离平方比较，避免昂贵的 sqrt 开方运算）
bool CircleIntersect(Vec2 a, float ra, Vec2 b, float rb);

}  // namespace bs
