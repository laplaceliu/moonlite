#pragma once

#include "moonlite/core/math.hpp"

#include <cmath>
#include <cstdint>

namespace moonlite::lunar_loom::detail {

inline constexpr int kGridHalf = 7;
inline constexpr int kGridDim = kGridHalf * 2 + 1;
inline constexpr float kTileSize = 2.0f;
inline constexpr int kTileValidR2 = 60; // lattice cells with gx^2 + gz^2 <= 60 (~15.5m radius)
inline constexpr float kPlayRadius = 15.02f;
inline constexpr int kMaxEnemies = 24;
inline constexpr int kMaxRifts = 3;
inline constexpr int kTotalRounds = 3;
inline constexpr float kScreenW = 1280.0f;
inline constexpr float kScreenH = 720.0f;

inline constexpr float kMaxHp = 100.0f;
inline constexpr float kMaxEnergy = 160.0f;
inline constexpr float kNodeCost = 3.4f;
inline constexpr float kEnergyRegen = 30.0f;
inline constexpr float kPlayerSpeed = 11.4f;
inline constexpr float kDashSpeed = 33.0f;
inline constexpr float kDashDuration = 0.18f;
inline constexpr float kDashCooldown = 1.0f;
inline constexpr float kPulseCooldown = 2.3f;
inline constexpr float kPulseRadius = 7.6f;
inline constexpr float kPlayerStartX = 0.0f;
inline constexpr float kPlayerStartY = 0.95f;
inline constexpr float kPlayerStartZ = 8.0f;

// Core palette (deep eclipse indigo, lunar ivory-gold, opal cyan, umbra magenta).
inline constexpr Vec3 kColGold{1.0f, 0.82f, 0.50f};
inline constexpr Vec3 kColWarmWhite{1.0f, 0.93f, 0.80f};
inline constexpr Vec3 kColCyan{0.32f, 0.82f, 1.0f};
inline constexpr Vec3 kColOpal{0.55f, 0.92f, 1.0f};
inline constexpr Vec3 kColMagenta{1.0f, 0.20f, 0.62f};
inline constexpr Vec3 kColCrimson{1.0f, 0.26f, 0.32f};
inline constexpr Vec3 kColViolet{0.62f, 0.34f, 1.0f};
inline constexpr Vec3 kColObsidian{0.028f, 0.036f, 0.072f};
inline constexpr Vec3 kColStone{0.065f, 0.075f, 0.12f};

inline float dist_xz_sq(const Vec3& a, const Vec3& b) noexcept {
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return dx * dx + dz * dz;
}

inline float clamp01(float v) noexcept {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline float smooth01(float t) noexcept {
    t = clamp01(t);
    return t * t * (3.0f - 2.0f * t);
}

inline float ease_out_cubic(float t) noexcept {
    const float u = 1.0f - clamp01(t);
    return 1.0f - u * u * u;
}

inline Vec3 hdr_gold() noexcept { return {2.6f, 1.78f, 0.78f}; }
inline Vec3 hdr_cyan() noexcept { return {0.42f, 1.72f, 2.55f}; }
inline Vec3 hdr_magenta() noexcept { return {2.9f, 0.28f, 1.55f}; }
inline Vec3 hdr_white() noexcept { return {3.1f, 2.55f, 1.85f}; }

} // namespace moonlite::lunar_loom::detail
