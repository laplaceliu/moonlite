#include "lunar_loom_game.hpp"

#include "lunar_loom_internal.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::lunar_loom {

using namespace detail;

namespace {

constexpr float kTwoPi = 6.28318530718f;

inline Quat yaw_q(float radians) noexcept {
    return Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, radians);
}

inline Vec3 mix3(const Vec3& a, const Vec3& b, float t) noexcept {
    return a + (b - a) * t;
}

inline Vec3 clamp_len_xz(Vec3 v, float max_len) noexcept {
    const float len = std::sqrt(v.x * v.x + v.z * v.z);
    if (len > max_len && len > 1e-5f) {
        const float s = max_len / len;
        v.x *= s;
        v.z *= s;
    }
    return v;
}

} // namespace

// ======================= Tiles =======================

void LunarLoomGame::update_tiles(float dt, float time_abs) noexcept {
    for (auto& tile : tiles_) {
        const float target = tile.purified ? 1.0f : 0.0f;
        if (tile.purified && tile.delay > 0.0f) {
            tile.delay -= dt;
            if (tile.delay <= 0.0f) {
                tile.delay = 0.0f;
                tile.pulse = 1.0f;
                const bool cyan = tile.variant != 0;
                engine_.renderer().particles().emit_burst(
                    {tile.center.x, 0.35f, tile.center.z}, 5u,
                    cyan ? Vec3{0.55f, 1.85f, 2.4f} : Vec3{2.5f, 1.7f, 0.72f},
                    0.8f, 3.6f, 0.085f, 0.62f);
            }
        } else {
            const float rate = tile.purified ? 7.0f : 4.2f;
            tile.glow += (target - tile.glow) * std::min(1.0f, dt * rate);
            if (std::fabs(target - tile.glow) < 0.003f) tile.glow = target;
        }
        if (tile.pulse > 0.0f) {
            tile.pulse = std::max(0.0f, tile.pulse - dt * 2.35f);
        }

        const float g = smooth01(tile.glow);
        const float shimmer = 0.5f + 0.5f * std::sin(time_abs * 1.8f + tile.phase * 2.1f);
        const float wave = 0.80f + 0.24f * std::sin(time_abs * 2.15f + tile.phase * 1.7f + tile.gx * 0.31f + tile.gz * 0.23f);

        const Vec3 base_col = mix3(Vec3{0.014f, 0.020f, 0.044f}, Vec3{0.64f, 0.52f, 0.32f}, g);
        const float roughness = 0.065f + 0.145f * g;
        const float metallic = 0.96f - 0.58f * g;
        Vec3 base_em = mix3(Vec3{0.002f, 0.004f, 0.012f},
                            Vec3{0.120f + 0.034f * shimmer, 0.078f + 0.022f * shimmer, 0.027f + 0.009f * shimmer}, g);
        base_em = base_em + Vec3{0.95f, 0.62f, 0.24f} * (tile.pulse * 0.28f);
        set_material(tile.base_ent, base_col, roughness, metallic, base_em);

        const bool cyan = tile.variant != 0;
        const Vec3 dark_in = cyan ? Vec3{0.045f, 0.085f, 0.15f} : Vec3{0.11f, 0.09f, 0.05f};
        const Vec3 lit_in = cyan ? Vec3{0.34f, 0.68f, 0.88f} : Vec3{0.95f, 0.70f, 0.32f};
        const Vec3 dark_em = cyan ? Vec3{0.045f, 0.15f, 0.42f} : Vec3{0.16f, 0.11f, 0.035f};
        const Vec3 lit_em = cyan ? Vec3{0.28f, 1.42f, 2.36f} : Vec3{2.55f, 1.54f, 0.44f};
        Vec3 in_em = mix3(dark_em * (0.72f + 0.28f * shimmer), lit_em * wave, g);
        in_em = in_em + lit_em * (tile.pulse * 1.0f);
        set_material(tile.inlay_ent, mix3(dark_in, lit_in, g), 0.16f - 0.02f * g, 0.30f + 0.16f * g, in_em);

        float bounce = tile.pulse * (0.11f + 0.07f * std::sin(tile.pulse * 9.4f));
        if (bounce < 0.0f) bounce = 0.0f;
        const float in_scale = 0.64f * (1.0f + 0.30f * tile.pulse);
        set_transform(tile.inlay_ent,
                      {tile.center.x, 0.245f + bounce, tile.center.z},
                      {in_scale, 0.04f + 0.045f * tile.pulse, in_scale},
                      yaw_q(0.785398f + tile.pulse * 0.55f));
    }
}

// ======================= Player & trail visuals =======================

void LunarLoomGame::update_trail_visuals(float dt) noexcept {
    (void)dt;
    const bool show_reticle = (phase_ == Phase::Playing) && !headless_selftest_;
    const float ret_spin = overall_clock_ * 0.75f;
    const float ret_pulse = 1.0f + 0.08f * std::sin(overall_clock_ * 5.2f);
    for (int k = 0; k < 4; ++k) {
        const EntityId part = reticle_parts_[static_cast<size_t>(k)];
        if (!part) continue;
        set_visible(part, show_reticle);
        if (!show_reticle) continue;
        const float a = ret_spin + static_cast<float>(k) * 1.5707963f;
        const Vec3 p{mouse_world_.x + std::cos(a) * 0.62f, 0.31f, mouse_world_.z + std::sin(a) * 0.62f};
        set_transform(part, p, {0.22f * ret_pulse, 0.055f, 0.16f * ret_pulse}, yaw_q(-(a + 0.785398f)));
        set_material(part, {0.58f, 0.84f, 1.0f}, 0.2f, 0.2f, {0.38f, 1.38f, 2.25f}, 0.68f);
    }

    const size_t n = trail_.size();
    if (n == 0) return;
    for (size_t i = 0; i < n; ++i) {
        const float head = (n <= 1) ? 1.0f : static_cast<float>(i) / static_cast<float>(n - 1);
        const float pulse = 0.86f + 0.22f * std::sin(overall_clock_ * 6.0f - static_cast<float>(i) * 0.6f);
        const Vec3 em = mix3(Vec3{0.16f, 1.02f, 2.05f}, Vec3{2.25f, 1.66f, 0.78f}, head * head) * pulse;
        const Vec3 col = mix3(Vec3{0.32f, 0.74f, 0.96f}, Vec3{1.0f, 0.82f, 0.52f}, head);
        if (trail_[i].bar_ent) {
            set_material(trail_[i].bar_ent, col, 0.16f, 0.25f, em * 1.10f);
        }
        if (trail_[i].joint_ent) {
            set_material(trail_[i].joint_ent, col, 0.14f, 0.3f, em * (1.45f + 0.30f * head));
        }
    }
}

void LunarLoomGame::update_player_visuals(float dt) noexcept {
    player_spin_ += dt;

    // Facing follows mouse in gameplay, velocity otherwise.
    Vec3 facing = player_facing_;
    if (phase_ == Phase::Playing && !headless_selftest_) {
        Vec3 to_mouse{mouse_world_.x - player_pos_.x, 0.0f, mouse_world_.z - player_pos_.z};
        if (to_mouse.length_sq() > 0.04f) facing = to_mouse.normalized();
    } else if (player_vel_.length_sq() > 0.5f) {
        facing = Vec3{player_vel_.x, 0.0f, player_vel_.z}.normalized();
    }
    if (facing.length_sq() < 0.01f) facing = {0.0f, 0.0f, -1.0f};
    player_facing_ = Vec3::lerp(player_facing_, facing, std::min(1.0f, dt * 9.0f));
    if (player_facing_.length_sq() < 0.001f) player_facing_ = facing;
    else player_facing_ = player_facing_.normalized();

    const float yaw = std::atan2(player_facing_.x, player_facing_.z);
    const Quat yaw_rot = yaw_q(yaw);
    const Vec3 right{std::cos(yaw), 0.0f, -std::sin(yaw)};
    const float bob = 0.11f * std::sin(overall_clock_ * 2.5f) + 0.035f * std::sin(overall_clock_ * 5.1f);
    const Vec3 center{player_pos_.x, 0.95f + bob, player_pos_.z};
    const float speed_frac = clamp01(Vec3{player_vel_.x, 0.0f, player_vel_.z}.length() / kPlayerSpeed);

    const float blink = (invuln_ > 0.0f && std::sin(overall_clock_ * 42.0f) < -0.15f) ? 0.32f : 1.0f;
    const float weave_glow = weaving_ ? 1.28f : 1.0f;
    const float combo_glow = 1.0f + 0.10f * static_cast<float>(combo_ - 1) + combo_flash_ * 0.35f;

    // Diamond core.
    const Quat core_rot = yaw_rot * yaw_q(0.785398f) * Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.10f + 0.12f * speed_frac);
    set_transform(player_core_, center + Vec3{0.0f, 0.08f, 0.0f}, {0.76f, 1.10f, 0.76f}, core_rot);
    set_material(player_core_, {0.98f, 0.78f, 0.42f}, 0.12f, 0.55f,
                 Vec3{1.95f, 1.36f, 0.56f} * (blink * weave_glow * combo_glow), 1.0f);

    // Swept light sails (moth wings).
    const float flap = weaving_ ? (0.5f + 0.5f * std::sin(overall_clock_ * 11.0f)) : (0.25f + 0.25f * std::sin(overall_clock_ * 3.2f));
    const float sweep = 0.46f + 0.30f * flap;
    const Vec3 wing_l_pos = center + right * (-0.56f - 0.12f * flap) + player_facing_ * (-0.06f) + Vec3{0.0f, 0.05f, 0.0f};
    const Vec3 wing_r_pos = center + right * ( 0.56f + 0.12f * flap) + player_facing_ * (-0.06f) + Vec3{0.0f, 0.05f, 0.0f};
    const Quat wing_l_rot = yaw_rot * yaw_q(-0.62f - sweep * 0.55f) * Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, -0.20f - 0.18f * flap);
    const Quat wing_r_rot = yaw_rot * yaw_q( 0.62f + sweep * 0.55f) * Quat::from_axis_angle({0.0f, 0.0f, 1.0f},  0.20f + 0.18f * flap);
    set_transform(player_wing_l_, wing_l_pos, {0.15f, 0.46f, 1.16f}, wing_l_rot);
    set_transform(player_wing_r_, wing_r_pos, {0.15f, 0.46f, 1.16f}, wing_r_rot);
    const Vec3 wing_em_a = Vec3{0.22f, 0.95f, 1.55f} * (0.72f + 0.36f * flap) * blink * weave_glow;
    const Vec3 wing_em_b = Vec3{0.95f, 0.72f, 0.34f} * (0.62f + 0.38f * (1.0f - flap)) * blink * weave_glow;
    set_material(player_wing_l_, {0.34f, 0.62f, 0.82f}, 0.17f, 0.55f, mix3(wing_em_b, wing_em_a, 0.30f + 0.45f * flap));
    set_material(player_wing_r_, {0.34f, 0.62f, 0.82f}, 0.17f, 0.55f, mix3(wing_em_a, wing_em_b, 0.30f + 0.45f * flap));

    // Segmented astrolabe rings (two rings of eight floating light shards each).
    const float ring_gain = 1.0f + 0.035f * static_cast<float>(combo_ - 1) + 0.06f * combo_flash_;
    const float dash_gain = (dash_t_ > 0.0f) ? 1.16f : 1.0f;
    const Vec3 gyro_center = center + Vec3{0.0f, 0.16f, 0.0f};
    const Quat ra = yaw_rot * Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.54f + 0.22f * std::sin(overall_clock_ * 1.1f)) *
                    yaw_q(overall_clock_ * 1.55f);
    const Quat rb = yaw_rot * Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, 0.88f + 0.28f * std::sin(overall_clock_ * 0.85f)) *
                    yaw_q(-overall_clock_ * 2.05f);
    const float rad_a = 1.04f * ring_gain * dash_gain;
    const float rad_b = 0.82f * ring_gain * dash_gain;
    const float seg_a = std::clamp(0.60f * rad_a, 0.34f, 0.66f);
    const float seg_b = std::clamp(0.56f * rad_b, 0.28f, 0.54f);
    const Vec3 em_a = Vec3{0.28f, 1.22f, 2.05f} * (0.82f + 0.20f * std::sin(overall_clock_ * 3.0f)) * blink;
    const Vec3 em_b = Vec3{1.90f, 1.24f, 0.48f} * (0.82f + 0.22f * std::sin(overall_clock_ * 2.4f + 1.3f)) * blink;
    for (int k = 0; k < 8; ++k) {
        const float a = static_cast<float>(k) * 0.785398f;
        const Vec3 local_a{std::cos(a) * rad_a, 0.0f, std::sin(a) * rad_a};
        const Vec3 local_b{std::cos(-a) * rad_b, 0.0f, std::sin(-a) * rad_b};
        const EntityId pa = player_ring_parts_[static_cast<size_t>(k)];
        const EntityId pb = player_ring_parts_[static_cast<size_t>(k + 8)];
        if (pa) {
            set_transform(pa, gyro_center + ra.rotate(local_a), {seg_a, 0.11f, 0.15f}, ra * yaw_q(-(a + 1.5707963f)));
            set_material(pa, {0.62f, 0.82f, 0.98f}, 0.14f, 0.90f, em_a);
        }
        if (pb) {
            set_transform(pb, gyro_center + rb.rotate(local_b), {seg_b, 0.10f, 0.13f}, rb * yaw_q(-(-a + 1.5707963f)));
            set_material(pb, {0.92f, 0.78f, 0.54f}, 0.14f, 0.90f, em_b);
        }
    }

    // Ambient sparkle / trail motes.
    emit_t_ -= dt;
    if (emit_t_ <= 0.0f) {
        const Vec3 pos{player_pos_.x, 0.96f + bob, player_pos_.z};
        if (weaving_) {
            engine_.renderer().particles().emit_burst(pos - player_facing_ * 0.25f, 3u, {0.42f, 1.45f, 2.2f}, 0.5f, 2.4f, 0.075f, 0.55f);
            emit_t_ = 0.045f;
        } else if (phase_ != Phase::Playing || speed_frac > 0.2f) {
            engine_.renderer().particles().emit_burst(pos, 2u, {2.35f, 1.65f, 0.72f}, 0.3f, 1.4f, 0.07f, 0.60f);
            emit_t_ = 0.085f;
        } else {
            emit_t_ = 0.12f;
        }
    }
}

// ======================= Enemies / rifts =======================

void LunarLoomGame::update_enemy_visuals(float dt) noexcept {
    (void)dt;
    for (auto& e : enemies_) {
        if (!e.active || !e.body) continue;
        const float grow = ease_out_cubic(clamp01(1.0f - e.spawn_t * 1.15f));
        const float spawn_pulse = (e.spawn_t > 0.0f) ? (0.55f + 0.45f * std::sin(overall_clock_ * 16.0f)) : 0.0f;
        float scale_mul = 0.22f + 0.78f * grow;
        if (e.kind == EnemyKind::Sovereign) scale_mul = 0.35f + 0.65f * grow;

        float bob_amp = 0.12f;
        float spin_speed = 0.9f;
        float body_w = 0.86f, body_h = 1.02f, body_d = 0.86f;
        Vec3 body_col{0.060f, 0.035f, 0.12f};
        Vec3 body_em{0.24f, 0.04f, 0.38f};
        Vec3 eye_col{1.0f, 0.55f, 0.82f};
        Vec3 eye_em = hdr_magenta();
        float eye_scale = 0.44f;
        float eye_forward = 0.20f;
        if (e.kind == EnemyKind::Lancer) {
            bob_amp = 0.15f; spin_speed = 1.7f; body_w = 0.70f; body_h = 1.24f; body_d = 0.70f;
            body_col = {0.10f, 0.035f, 0.05f}; body_em = {0.34f, 0.07f, 0.05f};
            eye_em = Vec3{3.35f, 0.72f, 0.26f}; eye_col = {1.0f, 0.72f, 0.45f}; eye_scale = 0.40f; eye_forward = 0.24f;
        } else if (e.kind == EnemyKind::Shade) {
            bob_amp = 0.10f; spin_speed = 0.55f; body_w = 1.08f; body_h = 1.16f; body_d = 1.08f;
            body_col = {0.05f, 0.03f, 0.13f}; body_em = {0.28f, 0.075f, 0.54f};
            eye_em = Vec3{1.70f, 0.36f, 2.80f}; eye_col = {0.80f, 0.62f, 1.0f}; eye_scale = 0.52f; eye_forward = 0.22f;
        } else if (e.kind == EnemyKind::Sovereign) {
            bob_amp = 0.16f; spin_speed = 0.35f; body_w = 2.35f; body_h = 2.70f; body_d = 2.35f;
            body_col = {0.05f, 0.028f, 0.095f}; body_em = {0.36f, 0.055f, 0.42f};
            eye_em = Vec3{3.70f, 0.28f, 1.55f}; eye_col = {1.0f, 0.62f, 0.85f}; eye_scale = 1.08f; eye_forward = 0.75f;
        }

        const float bob = std::sin(overall_clock_ * 2.7f + e.phase) * bob_amp;
        const Vec3 center{e.pos.x, e.height + bob, e.pos.z};
        const float spin = overall_clock_ * spin_speed + e.phase + (e.lunge_t > 0.0f ? 4.0f : 0.0f);
        const Quat rot = yaw_q(spin) * yaw_q(0.785398f) * Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.24f);
        const Vec3 scale{body_w * scale_mul, body_h * scale_mul, body_d * scale_mul};
        set_transform(e.body, center, scale, rot);

        const float flash = clamp01(e.flash);
        const float burn_flicker = (e.burn_t > 0.0f) ? (0.75f + 0.25f * std::sin(overall_clock_ * 22.0f + e.phase)) : 1.0f;
        const Vec3 em = body_em * (0.85f + 0.25f * std::sin(overall_clock_ * 3.1f + e.phase)) * burn_flicker + Vec3{2.4f, 1.2f, 1.9f} * flash * 1.3f;
        set_material(e.body, body_col, 0.22f, 0.5f, em);

        // Eye shard sits toward the player-facing side.
        const Vec3 to_player = (player_pos_ - e.pos);
        const Vec3 f2 = (to_player.length_sq() > 0.001f) ? Vec3{to_player.x, 0.0f, to_player.z}.normalized() : Vec3{0.0f, 0.0f, -1.0f};
        const Vec3 eye_pos = center + f2 * eye_forward + Vec3{0.0f, 0.10f * eye_scale, 0.0f};
        set_transform(e.eye, eye_pos, {eye_scale * scale_mul, eye_scale * scale_mul, eye_scale * scale_mul},
                      yaw_q(-overall_clock_ * 2.4f + e.phase) * yaw_q(0.785398f));
        const float eye_boost = (1.25f + 0.35f * std::sin(overall_clock_ * 6.0f + e.phase) + spawn_pulse * 1.8f + flash * 2.0f) * burn_flicker;
        set_material(e.eye, eye_col, 0.15f, 0.2f, eye_em * eye_boost);

        // Extra orbiting shards / fins.
        for (int k = 0; k < 3; ++k) {
            const EntityId ex = e.extra[static_cast<size_t>(k)];
            if (!ex) continue;
            if (e.kind == EnemyKind::Wisp) {
                if (k >= 2) {
                    set_visible(ex, false);
                    continue;
                }
                set_visible(ex, true);
                const float ang = overall_clock_ * 2.6f * ((k == 0) ? 1.0f : -1.0f) + e.phase;
                const Vec3 p = center + Vec3{std::cos(ang) * 0.78f, 0.20f * std::sin(ang * 1.3f + static_cast<float>(k)), std::sin(ang) * 0.78f};
                const float hs = 0.20f * scale_mul;
                set_transform(ex, p, {hs, hs * 1.7f, hs}, yaw_q(ang * 1.7f) * yaw_q(0.785398f));
                set_material(ex, {0.30f, 0.10f, 0.42f}, 0.18f, 0.4f,
                             Vec3{1.85f, 0.28f, 1.45f} * (0.9f + 0.25f * std::sin(overall_clock_ * 5.0f + ang)));
                continue;
            }
            set_visible(ex, true);
            if (e.kind == EnemyKind::Sovereign) {
                const float ang = overall_clock_ * (1.1f + 0.25f * static_cast<float>(k)) + e.extra_phase[static_cast<size_t>(k)] + e.phase;
                const float rad = 3.05f + 0.25f * static_cast<float>(k);
                const Vec3 p = center + Vec3{std::cos(ang) * rad, 0.25f * std::sin(ang * 2.0f + static_cast<float>(k)), std::sin(ang) * rad};
                const float s = 0.82f * (0.55f + 0.45f * grow) * (0.9f + 0.12f * std::sin(overall_clock_ * 5.0f + static_cast<float>(k)));
                set_transform(ex, p, {s, s * 1.45f, s}, yaw_q(ang * 1.6f) * yaw_q(0.785398f));
                set_material(ex, k == 0 ? Vec3{0.9f, 0.72f, 0.4f} : Vec3{0.55f, 0.25f, 0.7f}, 0.16f, 0.5f,
                             (k == 0 ? Vec3{2.5f, 1.55f, 0.6f} : Vec3{2.1f, 0.35f, 2.0f}) * (1.05f + 0.3f * std::sin(overall_clock_ * 4.0f + static_cast<float>(k))));
            } else if (e.kind == EnemyKind::Shade) {
                const float ang = overall_clock_ * 1.8f + static_cast<float>(k) * (kTwoPi / 3.0f) + e.phase;
                const Vec3 p = center + Vec3{std::cos(ang) * 0.95f, 0.10f * std::sin(ang * 2.0f), std::sin(ang) * 0.95f};
                const float s = 0.32f * scale_mul;
                set_transform(ex, p, {s, s, s}, yaw_q(ang + 0.785f));
                set_material(ex, {0.4f, 0.25f, 0.7f}, 0.18f, 0.4f, Vec3{1.75f, 0.38f, 2.8f} * (0.9f + 0.25f * std::sin(overall_clock_ * 4.0f + ang)));
            } else {
                // Lancer side blades (two are used, third stays hidden).
                if (k == 2) {
                    set_visible(ex, false);
                    continue;
                }
                const float side = (k == 0) ? -1.0f : 1.0f;
                const Vec3 side_dir = Vec3::cross(f2, Vec3{0.0f, 1.0f, 0.0f});
                const Vec3 p = center + side_dir * (side * 0.46f * scale_mul) - f2 * 0.08f;
                set_transform(ex, p, {0.16f * scale_mul, 0.42f * scale_mul, 0.95f * scale_mul},
                              yaw_q(std::atan2(f2.x, f2.z) + side * -0.45f));
                set_material(ex, {0.5f, 0.18f, 0.15f}, 0.2f, 0.5f, Vec3{2.5f, 0.58f, 0.22f} * (0.85f + 0.25f * std::sin(overall_clock_ * 5.0f + e.phase)));
            }
        }
    }

    // Sovereign eclipse halo: two interlocked rings of orbiting void shards.
    Enemy* boss = find_boss();
    const bool boss_ring_on = boss && boss->active && boss->spawn_t <= 0.0f;
    if (boss_ring_on) {
        const Vec3 c{boss->pos.x, boss->height + 0.25f, boss->pos.z};
        const Quat tilt_a = yaw_q(overall_clock_ * 0.75f) * Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.35f + 0.16f * std::sin(overall_clock_ * 0.6f));
        const Quat tilt_b = yaw_q(-overall_clock_ * 0.95f) * Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, 0.48f + 0.14f * std::sin(overall_clock_ * 0.7f));
        for (int k = 0; k < 12; ++k) {
            const EntityId part = boss_ring_parts_[static_cast<size_t>(k)];
            if (!part) continue;
            set_visible(part, true);
            const bool outer = k >= 6;
            const Quat& q = outer ? tilt_b : tilt_a;
            const float a = static_cast<float>(k % 6) * 1.0471976f;
            const float rad = (outer ? 3.45f : 2.75f) * (1.0f + 0.05f * std::sin(overall_clock_ * 2.6f + static_cast<float>(k)));
            const Vec3 p = c + q.rotate({std::cos(a) * rad, 0.0f, std::sin(a) * rad});
            const float sc = outer ? 0.50f : 0.62f;
            set_transform(part, p, {sc, sc * 1.45f, sc}, q * yaw_q(0.785398f + a));
            const Vec3 em = outer ? Vec3{2.35f, 1.55f, 0.55f} : Vec3{2.25f, 0.34f, 1.85f};
            set_material(part, outer ? Vec3{0.9f, 0.74f, 0.42f} : Vec3{0.48f, 0.22f, 0.58f}, 0.16f, 0.55f,
                         em * (0.88f + 0.28f * std::sin(overall_clock_ * 2.6f + static_cast<float>(k) * 0.8f)));
        }
    } else {
        for (const EntityId part : boss_ring_parts_) set_visible(part, false);
    }
}

void LunarLoomGame::update_rift_visuals(float dt) noexcept {
    (void)dt;
    for (auto& r : rifts_) {
        if (!r.active || !r.core) continue;
        const float bob = 0.14f * std::sin(overall_clock_ * 1.9f + r.phase);
        const float fl = clamp01(r.flash);
        const Vec3 center{r.pos.x, 1.26f + bob, r.pos.z};
        set_transform(r.core, center, {0.72f, 1.08f, 0.72f}, yaw_q(overall_clock_ * 0.6f + r.phase) * yaw_q(0.785f));
        set_material(r.core, {0.08f, 0.03f, 0.14f}, 0.20f, 0.5f,
                     Vec3{0.46f, 0.08f, 0.66f} * (0.9f + 0.35f * std::sin(overall_clock_ * 3.0f + r.phase) + fl * 1.6f));
        for (int k = 0; k < 2; ++k) {
            const EntityId ex = (k == 0) ? r.shard_a : r.shard_b;
            const float dir = (k == 0) ? 1.0f : -1.0f;
            const float ang = overall_clock_ * 1.15f * dir + r.phase + static_cast<float>(k) * 2.1f;
            const float rad = 1.25f;
            const Vec3 p = center + Vec3{std::cos(ang) * rad, 0.36f * std::sin(ang * 1.4f + static_cast<float>(k)), std::sin(ang) * rad};
            const float s = 0.28f;
            set_transform(ex, p, {s, s * 1.65f, s}, yaw_q(ang * 1.7f) * yaw_q(0.785f));
            set_material(ex, {0.24f, 0.10f, 0.34f}, 0.16f, 0.4f,
                         (k == 0 ? Vec3{1.45f, 0.24f, 1.20f} : Vec3{1.10f, 0.22f, 1.40f}) * (0.95f + 0.30f * std::sin(overall_clock_ * 4.0f + ang) + fl));
        }
        // Upright shadow stargate: eight shards circle the core in a vertical ring facing the camera.
        const float halo_t = overall_clock_ * (0.70f + fl * 1.8f) + r.phase;
        for (int k = 0; k < 8; ++k) {
            const EntityId h = r.halo[static_cast<size_t>(k)];
            if (!h) continue;
            const float a = halo_t + static_cast<float>(k) * 0.7853982f;
            const float wob = 0.16f * std::sin(a * 2.0f + overall_clock_ * 1.4f);
            const Vec3 p{center.x + std::cos(a) * 2.15f, center.y + std::sin(a) * 2.15f, center.z + wob};
            const float s = 0.26f + 0.05f * static_cast<float>(k % 2);
            const Quat spin = Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, a) * yaw_q(0.785398f);
            set_transform(h, p, {s, s * 1.9f, s * 0.85f}, spin);
            set_material(h, (k & 1) ? Vec3{0.20f, 0.11f, 0.32f} : Vec3{0.30f, 0.13f, 0.42f}, 0.16f, 0.45f,
                         ((k & 1) ? Vec3{1.15f, 0.22f, 1.65f} : Vec3{1.75f, 0.24f, 1.08f}) *
                             (0.88f + 0.26f * std::sin(overall_clock_ * 3.0f + static_cast<float>(k) + r.phase) + fl * 1.2f));
        }
    }
}

// ======================= Decor & FX =======================

void LunarLoomGame::update_decor(float dt, float time_abs) noexcept {
    (void)dt;
    const Quat arm_tilt = Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.18f) *
                          Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, -0.10f);
    const Quat arm_spin = yaw_q(time_abs * 0.035f) * arm_tilt;
    const Vec3 ring_center{0.0f, 8.7f + 0.20f * std::sin(time_abs * 0.42f), -5.8f};
    for (auto& bead : beads_) {
        if (!bead.ent) continue;
        const Vec3 local{std::cos(bead.angle) * 19.6f, 0.0f, std::sin(bead.angle) * 19.6f};
        const Vec3 pos = ring_center + arm_spin.rotate(local);
        const float sc = bead.scale * (1.0f + 0.12f * std::sin(time_abs * 2.2f + bead.angle * 3.0f));
        set_transform(bead.ent, pos, {sc, sc, sc}, yaw_q(0.785398f + time_abs * 0.30f + bead.angle));
        set_material(bead.ent, bead.base_color, 0.16f, 0.65f,
                     bead.emissive * (0.92f + 0.34f * std::sin(time_abs * 2.4f + bead.angle * 2.0f)));
    }
    for (auto& c : crystals_) {
        if (!c.ent) continue;
        if (auto* t = engine_.world().try_get_mut<Transform>(c.ent)) {
            t->position = {c.base.x, c.base.y + c.bob * std::sin(time_abs * 1.25f + c.phase), c.base.z};
            t->rotation = c.base_rot * yaw_q(time_abs * c.spin + c.phase);
            t->dirty = 1;
        }
    }
    for (auto& s : orbit_shards_) {
        if (!s.ent) continue;
        const float ang = s.angle0 + time_abs * s.angular_speed;
        if (auto* t = engine_.world().try_get_mut<Transform>(s.ent)) {
            t->position = {s.center.x + std::cos(ang) * s.radius,
                           s.height + s.bob_amp * std::sin(time_abs * 0.7f + s.bob_phase),
                           s.center.z + std::sin(ang) * s.radius};
            t->rotation = yaw_q(time_abs * s.spin + ang) * s.base_rot;
            t->dirty = 1;
        }
    }
}

void LunarLoomGame::emit_ring(const Vec3& center, float start_radius, float end_radius, float duration,
                              const Vec3& color, float light_intensity) noexcept {
    ShockRing* slot = nullptr;
    float worst = -1.0f;
    for (auto& r : rings_) {
        if (!r.active) {
            slot = &r;
            break;
        }
        const float frac = r.age / std::max(0.01f, r.duration);
        if (frac > worst) {
            worst = frac;
            slot = &r;
        }
    }
    if (!slot) return;
    slot->active = true;
    slot->center = {center.x, 0.32f, center.z};
    slot->age = 0.0f;
    slot->duration = std::max(0.05f, duration);
    slot->start_radius = std::max(0.1f, start_radius);
    slot->end_radius = std::max(slot->start_radius + 0.1f, end_radius);
    slot->r = color.x;
    slot->g = color.y;
    slot->b = color.z;
    slot->light_radius = end_radius * 1.25f;
    slot->light_intensity = light_intensity;
    for (size_t k = 0; k < ShockRing::kSegments; ++k) {
        if (slot->parts[k]) set_visible(slot->parts[k], true);
    }
}

void LunarLoomGame::update_fx(float dt) noexcept {
    chromatic_ = std::max(0.0f, chromatic_ - dt * 2.4f);
    sky_flash_ = std::max(0.0f, sky_flash_ - dt * 1.65f);
    combo_flash_ = std::max(0.0f, combo_flash_ - dt * 2.3f);
    shake_ = std::max(0.0f, shake_ - dt * 3.1f);
    damage_vignette_ = std::max(0.0f, damage_vignette_ - dt * 1.8f);
    sever_ui_t_ = std::max(0.0f, sever_ui_t_ - dt);
    energy_warn_t_ = std::max(0.0f, energy_warn_t_ - dt);
    round_banner_t_ += dt;

    energy_pulse_ = clamp01(combo_flash_ * 0.62f + (weaving_ ? 0.22f : 0.0f) + sky_flash_ * 0.55f + 0.10f * static_cast<float>(combo_ - 1));

    if (screen_shock_t_ > 0.0f) {
        screen_shock_t_ = std::max(0.0f, screen_shock_t_ - dt);
        const float p = 1.0f - clamp01(screen_shock_t_ / std::max(0.05f, screen_shock_duration_));
        screen_shock_radius_ = 0.03f + 0.62f * ease_out_cubic(p);
        const float inv = 1.0f - p;
        screen_shock_strength_ = inv * inv * 1.35f;
    } else {
        screen_shock_strength_ = 0.0f;
        screen_shock_radius_ = 0.0f;
    }

    for (auto& ring : rings_) {
        if (!ring.active) continue;
        ring.age += dt;
        const float p = clamp01(ring.age / std::max(0.02f, ring.duration));
        if (p >= 1.0f) {
            ring.active = false;
            for (const EntityId part : ring.parts) {
                if (part) set_visible(part, false);
            }
            continue;
        }
        const float radius = ring.start_radius + (ring.end_radius - ring.start_radius) * ease_out_cubic(p);
        const float fade = std::pow(1.0f - p, 1.25f);
        const float circumference = 2.0f * 3.14159265f * radius;
        const float seg_len = std::clamp(circumference / static_cast<float>(ShockRing::kSegments) * 0.66f, 0.16f, 3.2f);
        const Vec3 c{ring.r, ring.g, ring.b};
        const Vec3 seg_col = mix3(c, Vec3{1.0f, 1.0f, 1.0f}, 0.22f);
        const Vec3 seg_em = c * (3.4f * (0.55f + 0.65f * fade));
        const float alpha = 0.90f * fade;
        for (size_t k = 0; k < ShockRing::kSegments; ++k) {
            const EntityId part = ring.parts[k];
            if (!part) continue;
            const float a = (static_cast<float>(k) / static_cast<float>(ShockRing::kSegments)) * 6.2831853f;
            const Vec3 pos{ring.center.x + std::cos(a) * radius, 0.34f + 0.05f * fade, ring.center.z + std::sin(a) * radius};
            set_transform(part, pos, {seg_len, 0.13f + 0.20f * fade, 0.14f + 0.12f * fade}, yaw_q(-(a + 1.5707963f)));
            set_material(part, seg_col, 0.14f, 0.1f, seg_em, alpha);
        }
    }
}

void LunarLoomGame::update_float_texts(float dt) noexcept {
    for (size_t i = 0; i < float_texts_.size();) {
        float_texts_[i].age += dt;
        if (float_texts_[i].age >= float_texts_[i].life) {
            float_texts_.erase(float_texts_.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

void LunarLoomGame::add_float_text(const std::string& text, const Vec3& world, float scale,
                                   float r, float g, float b) noexcept {
    if (float_texts_.size() >= 14) {
        float_texts_.erase(float_texts_.begin());
    }
    FloatText ft{};
    ft.text = text;
    ft.world = world;
    ft.scale = scale;
    ft.r = r;
    ft.g = g;
    ft.b = b;
    ft.life = 1.15f;
    float_texts_.push_back(std::move(ft));
}

// ======================= Camera / scene =======================

void LunarLoomGame::update_camera(float dt, const platform::InputSnapshot& in) noexcept {
    Vec3 desired_pos = cam_.position;
    Vec3 desired_target = cam_.target;
    float blend = 1.0f - std::exp(-dt * 6.0f);

    if (phase_ == Phase::Attract) {
        desired_target = {-5.2f + 1.2f * std::sin(overall_clock_ * 0.11f), 1.85f,
                          -2.8f + 0.6f * std::cos(overall_clock_ * 0.09f)};
        desired_pos = desired_target + Vec3{4.7f + std::sin(overall_clock_ * 0.07f) * 0.9f, 7.0f, 21.5f};
        blend = 1.0f - std::exp(-dt * 2.4f);
    } else if (phase_ == Phase::Victory) {
        desired_target = {0.0f, 1.9f, 0.0f};
        desired_pos = {std::sin(overall_clock_ * 0.16f) * 10.5f, 10.6f,
                       19.5f + std::cos(overall_clock_ * 0.16f) * 3.5f};
        blend = 1.0f - std::exp(-dt * 1.8f);
    } else {
        cam_focus_.x += (player_pos_.x - cam_focus_.x) * (1.0f - std::exp(-dt * 5.5f));
        cam_focus_.z += (player_pos_.z - cam_focus_.z) * (1.0f - std::exp(-dt * 5.5f));
        const float mx = (phase_ == Phase::Playing) ? (in.mouse_x - 0.5f) : 0.0f;
        const float my = (phase_ == Phase::Playing) ? (in.mouse_y - 0.5f) : 0.0f;
        desired_target = {cam_focus_.x * 0.74f + mx * 2.2f, 1.35f,
                          cam_focus_.z * 0.74f - 2.4f + my * 0.9f};
        desired_pos = desired_target + Vec3{0.0f, 7.1f, 22.0f};
    }

    cam_target_smooth_ = Vec3::lerp(cam_target_smooth_, desired_target, blend);
    cam_pos_smooth_ = Vec3::lerp(cam_pos_smooth_, desired_pos, blend);

    const float s = shake_ * shake_;
    const Vec3 jitter{std::sin(overall_clock_ * 91.0f) * 0.42f * s,
                      std::sin(overall_clock_ * 113.0f + 1.7f) * 0.28f * s,
                      std::cos(overall_clock_ * 83.0f) * 0.36f * s};
    cam_.position = cam_pos_smooth_ + jitter;
    cam_.target = cam_target_smooth_ + jitter * 0.35f;
    cam_.fov_y_rad = 0.96f + 0.015f * energy_pulse_;
    cam_.aspect = 16.0f / 9.0f;
    cam_.z_near = 0.15f;
    cam_.z_far = 260.0f;
    engine_.set_camera(cam_);

    cam_fwd_ = (cam_.target - cam_.position).normalized();
    cam_right_ = Vec3::cross(cam_fwd_, Vec3{0.0f, 1.0f, 0.0f}).normalized();
    cam_up_ = Vec3::cross(cam_right_, cam_fwd_).normalized();

    // Mouse ray -> ground plane (y = 0.30) for reticle aiming.
    if (phase_ == Phase::Playing && !headless_selftest_) {
        const float ndc_x = in.mouse_x * 2.0f - 1.0f;
        const float ndc_y = 1.0f - in.mouse_y * 2.0f;
        const float tan_half = std::tan(cam_.fov_y_rad * 0.5f);
        const Vec3 ray_dir = (cam_fwd_ + cam_right_ * (ndc_x * tan_half * cam_.aspect) +
                              cam_up_ * (ndc_y * tan_half)).normalized();
        if (ray_dir.y < -0.02f) {
            const float t = (0.30f - cam_.position.y) / ray_dir.y;
            if (t > 0.0f) {
                Vec3 hit = cam_.position + ray_dir * t;
                mouse_world_ = clamp_len_xz(hit, kPlayRadius + 0.1f);
                mouse_world_.y = 0.30f;
            }
        }
    } else {
        mouse_world_ = {player_pos_.x, 0.30f, player_pos_.z};
    }
}

void LunarLoomGame::update_scene_fx(float dt, const platform::InputSnapshot& in) noexcept {
    (void)dt;
    (void)in;
    render::SceneFxState fx{};
    fx.dir_light_dir = Vec3{-0.38f, 0.74f, -0.46f}.normalized();
    fx.dir_light_color = {0.56f, 0.70f, 1.0f};
    fx.dir_light_intensity = 1.08f;
    fx.ibl_strength = 0.30f + 0.08f * energy_pulse_;
    fx.ssr_strength = 0.96f;
    fx.bloom_intensity = 0.44f + 0.20f * energy_pulse_ + 0.22f * sky_flash_;
    fx.exposure = 1.02f + 0.045f * sky_flash_;
    fx.chromatic_aberration = chromatic_;
    fx.shockwave_uv[0] = screen_shock_u_;
    fx.shockwave_uv[1] = screen_shock_v_;
    fx.shockwave_radius = screen_shock_radius_;
    fx.shockwave_strength = screen_shock_strength_;
    fx.time_sec = overall_clock_;
    fx.clear_rgba[0] = 0.008f;
    fx.clear_rgba[1] = 0.012f;
    fx.clear_rgba[2] = 0.032f;
    fx.clear_rgba[3] = 1.0f;
    fx.debug_view = render::RenderDebugView::Final;
    fx.skybox_enabled = false;
    fx.fxaa_enabled = true;
    fx.taa_enabled = false;
    engine_.renderer().set_scene_fx(fx);
}

void LunarLoomGame::submit_lights(float dt) noexcept {
    (void)dt;
    engine_.clear_point_lights();
    auto add = [&](const Vec3& pos, float radius, const Vec3& color, float intensity) {
        if (intensity <= 0.01f) return;
        engine_.submit_point_light(render::PointLight{pos, radius, color, intensity,
                                                      {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false});
    };

    const float weave_boost = weaving_ ? 1.24f : 1.0f;
    add({player_pos_.x, 2.0f, player_pos_.z}, 14.5f, {1.0f, 0.82f, 0.54f},
        (3.35f + 0.30f * std::sin(overall_clock_ * 4.2f)) * weave_boost);

    if (phase_ == Phase::Playing || phase_ == Phase::RoundClear || phase_ == Phase::Intro) {
        for (const auto& r : rifts_) {
            if (!r.active) continue;
            add({r.pos.x, 1.9f, r.pos.z}, 8.5f, {0.82f, 0.24f, 1.0f},
                2.4f * (0.85f + 0.25f * std::sin(overall_clock_ * 2.8f + r.phase) + r.flash * 1.4f));
        }
        for (const auto& e : enemies_) {
            if (!e.active || e.spawn_t > 0.0f) continue;
            Vec3 col = {1.0f, 0.25f, 0.78f};
            float rad = 5.4f;
            float inten = 1.7f;
            if (e.kind == EnemyKind::Lancer) { col = {1.0f, 0.38f, 0.20f}; rad = 5.8f; inten = 1.8f; }
            else if (e.kind == EnemyKind::Shade) { col = {0.55f, 0.32f, 1.0f}; rad = 6.6f; inten = 2.1f; }
            else if (e.kind == EnemyKind::Sovereign) { col = {1.0f, 0.22f, 0.72f}; rad = 15.0f; inten = 4.4f; }
            add({e.pos.x, e.height + 0.35f, e.pos.z}, rad, col, inten * (0.9f + 0.2f * std::sin(overall_clock_ * 5.0f + e.phase)) + e.flash * 1.6f);
        }
    }

    for (const auto& ring : rings_) {
        if (!ring.active || ring.light_intensity <= 0.01f) continue;
        const float p = clamp01(ring.age / std::max(0.02f, ring.duration));
        const float fade = (1.0f - p) * (1.0f - p);
        add({ring.center.x, 1.6f, ring.center.z}, ring.light_radius, {ring.r, ring.g, ring.b},
            ring.light_intensity * fade * (0.7f + 0.6f * p));
    }
}

// ======================= Projection / math queries =======================

void LunarLoomGame::project_to_screen(const Vec3& world, float& out_x, float& out_y) const noexcept {
    const Mat4 view = Mat4::look_at(cam_.position, cam_.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_zo(cam_.fov_y_rad, cam_.aspect, cam_.z_near, cam_.z_far);
    const Mat4 vp = proj * view;
    const float x = world.x, y = world.y, z = world.z;
    const float cx = vp.m[0] * x + vp.m[4] * y + vp.m[8] * z + vp.m[12];
    const float cy = vp.m[1] * x + vp.m[5] * y + vp.m[9] * z + vp.m[13];
    const float cw = vp.m[3] * x + vp.m[7] * y + vp.m[11] * z + vp.m[15];
    const float inv_w = (std::fabs(cw) > 1e-5f) ? (1.0f / cw) : 0.0f;
    out_x = (cx * inv_w * 0.5f + 0.5f) * kScreenW;
    out_y = (0.5f - cy * inv_w * 0.5f) * kScreenH;
}

bool LunarLoomGame::cell_in_bounds(int gx, int gz) const noexcept {
    return gx >= -kGridHalf && gx <= kGridHalf && gz >= -kGridHalf && gz <= kGridHalf;
}

int LunarLoomGame::cell_index(int gx, int gz) const noexcept {
    if (!cell_in_bounds(gx, gz)) return -1;
    return tile_index_[gz + kGridHalf][gx + kGridHalf];
}

int LunarLoomGame::world_to_cell(float x, float z, int& out_gx, int& out_gz) const noexcept {
    out_gx = static_cast<int>(std::lround(x / kTileSize));
    out_gz = static_cast<int>(std::lround(z / kTileSize));
    return cell_index(out_gx, out_gz);
}

Vec3 LunarLoomGame::cell_center(int gx, int gz) const noexcept {
    return {static_cast<float>(gx) * kTileSize, 0.0f, static_cast<float>(gz) * kTileSize};
}

bool LunarLoomGame::is_purified_at(const Vec3& pos) const noexcept {
    int gx = 0, gz = 0;
    const int idx = world_to_cell(pos.x, pos.z, gx, gz);
    return idx >= 0 && tiles_[static_cast<size_t>(idx)].purified;
}

float LunarLoomGame::rand01() noexcept {
    rng_state_ ^= rng_state_ << 13;
    rng_state_ ^= rng_state_ >> 17;
    rng_state_ ^= rng_state_ << 5;
    return static_cast<float>(rng_state_ & 0x00FFFFFFu) / 16777216.0f;
}

float LunarLoomGame::rand_range(float a, float b) noexcept {
    return a + (b - a) * rand01();
}

uint32_t LunarLoomGame::count_alive_enemies() const noexcept {
    uint32_t n = 0;
    for (const auto& e : enemies_) {
        if (e.active) ++n;
    }
    return n;
}

const RoundConfig& LunarLoomGame::round_config() const noexcept {
    static const RoundConfig kRounds[kTotalRounds] = {
        {"第一章", "弦月", "CRESCENT", "I", "以光为线，向初升的镜面落下第一笔。",
         0.40f, 2, 3, 5.8f, 1, 0.00f, 0.00f, 1.00f, false},
        {"第二章", "望月", "GIBBOUS", "II", "蚀影学会预判你的轨迹——别让它们碰到光。",
         0.55f, 3, 5, 4.6f, 2, 0.34f, 0.08f, 1.07f, false},
        {"第三章", "月蚀", "ECLIPSE", "III", "蚀月君主正在吞噬镜面。织出最大的环，将它一并封印。",
         0.70f, 3, 7, 3.7f, 3, 0.36f, 0.18f, 1.15f, true},
    };
    const int idx = std::clamp(round_, 0, kTotalRounds - 1);
    return kRounds[idx];
}

char LunarLoomGame::compute_rank() const noexcept {
    const float time_bonus = std::max(0.0f, 320.0f - run_time_) * 0.36f;
    const float rating = hp_ * 1.0f + static_cast<float>(std::max(0, max_combo_ - 1)) * 13.0f + time_bonus -
                         static_cast<float>(hits_taken_) * 9.0f;
    if (rating >= 172.0f) return 'S';
    if (rating >= 132.0f) return 'A';
    if (rating >= 92.0f) return 'B';
    return 'C';
}

} // namespace moonlite::lunar_loom
