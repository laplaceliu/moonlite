#include "lunar_loom_game.hpp"

#include "lunar_loom_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::lunar_loom {

using namespace detail;

namespace {

constexpr float kTwoPi = 6.28318530718f;

inline Vec3 xz(const Vec3& v) noexcept { return {v.x, 0.0f, v.z}; }

bool point_in_poly(const int* pxs, const int* pzs, int n, float x, float z) noexcept {
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const float xi = static_cast<float>(pxs[i]);
        const float zi = static_cast<float>(pzs[i]);
        const float xj = static_cast<float>(pxs[j]);
        const float zj = static_cast<float>(pzs[j]);
        if (((zi > z) != (zj > z)) && (x < (xj - xi) * (z - zi) / (zj - zi) + xi)) {
            inside = !inside;
        }
    }
    return inside;
}

struct AutoLoop {
    int x0, z0, x1, z1;
};

constexpr AutoLoop kAutoLoops[9] = {
    {-6, -4, 6, -2},
    {-6, -1, 6,  1},
    {-6,  2, 6,  4},
    {-4, -6, 4, -5},
    {-4,  5, 4,  6},
    {-3, -7, 3, -6},
    {-3,  6, 3,  7},
    {-7, -3, -6, 3},
    { 6, -3, 7,  3},
};

} // namespace

// ======================= JS request polling =======================

void LunarLoomGame::poll_js_requests() noexcept {
    if (headless_selftest_) return;
#if defined(__EMSCRIPTEN__)
    const int start_req = EM_ASM_INT({
        if (typeof window === 'undefined') return 0;
        if (window.__lunarRequestStart) {
            window.__lunarRequestStart = false;
            return 1;
        }
        return 0;
    });
    const int restart_req = EM_ASM_INT({
        if (typeof window === 'undefined') return 0;
        if (window.__lunarRequestRestart) {
            window.__lunarRequestRestart = false;
            return 1;
        }
        return 0;
    });
    if (start_req && phase_ == Phase::Attract) {
        start_run();
    } else if (restart_req && (phase_ == Phase::Victory || phase_ == Phase::GameOver)) {
        start_run();
    }
#endif
}

void LunarLoomGame::send_result(bool win) noexcept {
    if (headless_selftest_) return;
#if defined(__EMSCRIPTEN__)
    char rank_buf[2]{win ? rank_ : '-', '\0'};
    EM_ASM({
        if (typeof window === 'undefined') return;
        if (window.__lunarShowResult) {
            window.__lunarShowResult({
                win: $0 !== 0,
                score: $1,
                round: $2,
                maxCombo: $3,
                time: $4,
                hp: $5,
                rank: UTF8ToString($6),
                tiles: $7,
                hits: $8,
                loops: $9
            });
        }
    }, win ? 1 : 0, static_cast<int>(score_), round_ + 1, max_combo_,
       static_cast<double>(run_time_), static_cast<int>(hp_), rank_buf,
       static_cast<int>(total_tiles_claimed_), static_cast<int>(hits_taken_), static_cast<int>(loops_closed_));
#else
    (void)win;
#endif
}

// ======================= Attract / run / round flow =======================

void LunarLoomGame::prepare_attract() noexcept {
    phase_ = Phase::Attract;
    round_ = 0;
    slowmo_ = 1.0f;
    slowmo_timer_ = 0.0f;
    combo_ = 1;
    max_combo_ = 1;
    combo_timer_ = 0.0f;
    combo_flash_ = 0.0f;
    attract_t_ = 0.0f;
    attract_pulse_t_ = 0.0f;
    weaving_ = false;
    prev_fire_down_ = false;
    energy_ = kMaxEnergy;
    energy_regen_delay_ = 0.0f;
    invuln_ = 0.0f;
    dash_t_ = 0.0f;
    dash_cd_ = 0.0f;
    pulse_cd_ = 0.0f;
    chromatic_ = 0.0f;
    sky_flash_ = 0.0f;
    shake_ = 0.0f;
    screen_shock_t_ = 0.0f;
    round_banner_t_ = 0.0f;
    damage_vignette_ = 0.0f;
    result_sent_ = false;
    js_music_level_ = -1.0f;

    for (auto& node : trail_) {
        destroy_entity(node.bar_ent);
        destroy_entity(node.joint_ent);
    }
    trail_.clear();
    float_texts_.clear();

    for (auto& ring : rings_) {
        ring.active = false;
        for (const EntityId part : ring.parts) set_visible(part, false);
    }
    for (auto& e : enemies_) {
        if (e.active) {
            destroy_entity(e.body);
            destroy_entity(e.eye);
            for (auto& ex : e.extra) destroy_entity(ex);
        }
        e = Enemy{};
    }
    for (auto& rift : rifts_) {
        rift.active = false;
        set_visible(rift.core, false);
        set_visible(rift.shard_a, false);
        set_visible(rift.shard_b, false);
        for (const EntityId h : rift.halo) set_visible(h, false);
    }
    for (const EntityId part : boss_ring_parts_) set_visible(part, false);
    for (const EntityId part : reticle_parts_) set_visible(part, false);

    // Attract tableau: a glowing crescent moon cradled by a dotted orbit on the mirror.
    uint32_t purified = 0;
    for (auto& tile : tiles_) {
        const float fx = static_cast<float>(tile.gx);
        const float fz = static_cast<float>(tile.gz);
        const float r = std::sqrt(fx * fx + fz * fz);
        const float cut_r = std::sqrt((fx - 1.65f) * (fx - 1.65f) + (fz + 0.65f) * (fz + 0.65f));
        const bool crescent = (r <= 5.4f) && (cut_r > 4.55f);
        const bool orbit = (r >= 8.2f && r <= 9.8f) && ((((tile.gx * 3 + tile.gz * 5) % 4) + 4) % 4 == 0);
        const bool halo = (r >= 11.2f && r <= 12.1f) && ((((tile.gx * 7 + tile.gz * 3) % 7) + 7) % 7 == 0);
        const bool on = crescent || orbit || halo;
        tile.purified = on;
        tile.glow = on ? 1.0f : 0.0f;
        tile.delay = 0.0f;
        tile.pulse = 0.0f;
        if (on) ++purified;
    }
    tiles_purified_ = purified;
    tiles_total_ = static_cast<uint32_t>(tiles_.size());

    player_pos_ = {-2.2f, kPlayerStartY, 3.2f};
    player_vel_ = {0.0f, 0.0f, 0.0f};
    player_facing_ = {0.0f, 0.0f, -1.0f};
    cam_focus_ = {0.0f, 0.0f, 0.0f};
    cam_pos_smooth_ = {-0.5f, 8.85f, 18.7f};
    cam_target_smooth_ = {-5.2f, 1.85f, -2.8f};

    // Attract-mode showcase weave: a completed crescent loop of light inlaid across the mirror.
    static constexpr int kAttractPath[][2] = {
        {-3, 4}, {-2, 4}, {-1, 4}, {0, 4}, {1, 4}, {2, 4}, {3, 4}, {3, 3}, {3, 2}, {3, 1},
        {2, 1}, {1, 1}, {0, 1}, {-1, 1}, {-2, 1}, {-3, 1}, {-3, 2}, {-3, 3}, {-3, 4},
    };
    constexpr int kAttractPathCount = static_cast<int>(sizeof(kAttractPath) / sizeof(kAttractPath[0]));
    for (int i = 0; i < kAttractPathCount; ++i) {
        const int gx = kAttractPath[i][0];
        const int gz = kAttractPath[i][1];
        const Vec3 cur = cell_center(gx, gz);
        EntityId bar = EntityId::null();
        if (i > 0) {
            const Vec3 prev = cell_center(kAttractPath[i - 1][0], kAttractPath[i - 1][1]);
            const bool along_z = (gz != kAttractPath[i - 1][1]);
            const Vec3 mid{(prev.x + cur.x) * 0.5f, 0.38f, (prev.z + cur.z) * 0.5f};
            bar = spawn_box(mid, along_z ? Vec3{0.29f, 0.22f, 2.03f} : Vec3{2.03f, 0.22f, 0.29f},
                            {0.62f, 0.86f, 1.0f}, 0.16f, 0.25f, hdr_cyan());
        }
        const EntityId joint = spawn_box({cur.x, 0.42f, cur.z}, {0.42f, 0.28f, 0.42f}, {0.95f, 0.86f, 0.68f}, 0.14f, 0.3f,
                                         hdr_white(), Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785398f));
        trail_.push_back(TrailNode{gx, gz, bar, joint});
    }
    js_hide_result();
    js_set_music(0);
}

void LunarLoomGame::start_run() noexcept {
    score_ = 0;
    combo_ = 1;
    max_combo_ = 1;
    combo_timer_ = 0.0f;
    combo_flash_ = 0.0f;
    hp_ = kMaxHp;
    energy_ = kMaxEnergy;
    energy_regen_delay_ = 0.0f;
    loops_closed_ = 0;
    enemies_slain_ = 0;
    total_tiles_claimed_ = 0;
    hits_taken_ = 0;
    round_bonus_ = 0;
    run_time_ = 0.0f;
    round_time_ = 0.0f;
    victory_ = false;
    result_sent_ = false;
    rank_ = '-';
    auto_stage_ = 0;
    auto_loop_idx_ = 0;
    auto_waypoint_ = 0;
    auto_last_loops_ = 0;
    auto_last_round_ = -1;
    auto_retry_t_ = 0.0f;
    rng_state_ = 0x6C8E9CF5u;
    for (auto& e : enemies_) {
        if (e.active) {
            destroy_entity(e.body);
            destroy_entity(e.eye);
            for (auto& ex : e.extra) destroy_entity(ex);
        }
        e = Enemy{};
    }
    js_hide_result();
    js_sfx("start", 0.0);
    begin_round(0);
}

void LunarLoomGame::begin_round(int round_index) noexcept {
    round_ = std::clamp(round_index, 0, kTotalRounds - 1);
    const RoundConfig& cfg = round_config();
    phase_ = Phase::Intro;
    phase_timer_ = 2.15f;
    round_banner_t_ = 0.0f;
    round_banner_duration_ = 2.15f;
    round_time_ = 0.0f;
    slowmo_ = 1.0f;
    slowmo_timer_ = 0.0f;
    combo_ = 1;
    combo_timer_ = 0.0f;
    combo_flash_ = 0.0f;
    energy_ = kMaxEnergy;
    energy_regen_delay_ = 0.0f;
    if (round_ > 0) hp_ = std::min(kMaxHp, hp_ + 24.0f);

    // Clear trail & transient actors.
    for (auto& node : trail_) {
        destroy_entity(node.bar_ent);
        destroy_entity(node.joint_ent);
    }
    trail_.clear();
    weaving_ = false;
    prev_fire_down_ = false;
    float_texts_.clear();
    for (auto& e : enemies_) {
        if (e.active) {
            destroy_entity(e.body);
            destroy_entity(e.eye);
            for (auto& ex : e.extra) destroy_entity(ex);
        }
        e = Enemy{};
    }
    for (auto& ring : rings_) {
        ring.active = false;
        for (const EntityId part : ring.parts) set_visible(part, false);
    }
    for (const EntityId part : boss_ring_parts_) set_visible(part, false);
    for (auto& r : rifts_) {
        r.active = false;
        set_visible(r.core, false);
        set_visible(r.shard_a, false);
        set_visible(r.shard_b, false);
        for (const EntityId h : r.halo) set_visible(h, false);
    }

    // Reset the mirror tiles; glow decays smoothly so the previous chapter fades into obsidian.
    for (auto& tile : tiles_) {
        tile.purified = false;
        tile.delay = 0.0f;
        tile.pulse = 0.0f;
    }
    tiles_purified_ = 0;

    // Reset the Lumen Moth at the southern threshold.
    player_pos_ = {kPlayerStartX, kPlayerStartY, kPlayerStartZ};
    player_vel_ = {0.0f, 0.0f, 0.0f};
    player_facing_ = {0.0f, 0.0f, -1.0f};
    cam_focus_ = player_pos_;
    dash_t_ = 0.0f;
    dash_cd_ = 0.0f;
    pulse_cd_ = 0.0f;
    invuln_ = 1.8f;
    emit_t_ = 0.0f;

    // Place shadow rifts on dark, well-spaced mirror cells.
    active_rifts_ = std::min(cfg.rift_count, kMaxRifts);
    for (int i = 0; i < active_rifts_; ++i) {
        Rift& r = rifts_[static_cast<size_t>(i)];
        int gx = 0, gz = 0;
        if (pick_random_dark_cell(8.2f, 6.4f, gx, gz) == 0) {
            gx = -4 + i * 4;
            gz = -5;
        }
        r.active = true;
        r.gx = gx;
        r.gz = gz;
        r.pos = cell_center(gx, gz);
        r.phase = rand01() * kTwoPi;
        r.spawn_cd = 2.3f + 0.75f * static_cast<float>(i);
        r.flash = 1.0f;
        set_visible(r.core, true);
        set_visible(r.shard_a, true);
        set_visible(r.shard_b, true);
        for (const EntityId h : r.halo) set_visible(h, true);
    }

    const uint32_t px = 0;
    for (int i = 0; i < 64; ++i) {
        const float ang = static_cast<float>(i) * 0.098f + px;
        const float rad = 1.0f + static_cast<float>(i) * 0.085f;
        const Vec3 p{std::cos(ang) * rad * 0.9f, 0.55f, 8.0f + std::sin(ang) * rad * 0.45f};
        engine_.renderer().particles().emit_burst(p, 2u, (i & 1) ? Vec3{0.55f, 1.85f, 2.4f} : Vec3{2.5f, 1.7f, 0.72f},
                                                  0.7f, 3.0f, 0.09f, 0.9f);
    }
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.9f, 12.0f, 0.95f, {1.0f, 0.78f, 0.42f}, 4.2f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.4f, 8.5f, 0.72f, {0.45f, 0.82f, 1.0f}, 2.2f);
    sky_flash_ = 1.0f;
    chromatic_ = 0.45f;
    shake_ = 0.25f;
    js_set_music(1 + round_);
    js_sfx("roundStart", static_cast<double>(round_));
}

void LunarLoomGame::spawn_round_actors() noexcept {
    const RoundConfig& cfg = round_config();
    const float speed_scale = cfg.speed_scale;

    if (cfg.spawn_boss) {
        int gx = 0, gz = 0;
        if (pick_random_dark_cell(8.5f, 0.0f, gx, gz) != 0) {
            const Vec3 p = cell_center(gx, gz);
            spawn_enemy(EnemyKind::Sovereign, p, -1, 1.45f);
            emit_ring(p, 1.0f, 9.0f, 0.9f, {1.0f, 0.28f, 0.76f}, 3.6f);
            engine_.renderer().particles().emit_burst({p.x, 2.2f, p.z}, 160u, {2.8f, 0.30f, 1.6f}, 3.0f, 11.0f, 0.14f, 1.15f);
            add_float_text("蚀月君主 降临", {p.x, 3.3f, p.z}, 1.25f, 1.0f, 0.42f, 0.72f);
            js_sfx("bossSpawn", 0.0);
        }
    }

    for (int i = 0; i < cfg.initial_enemies; ++i) {
        EnemyKind kind = EnemyKind::Wisp;
        const float roll = rand01();
        const float shade_th = cfg.shade_chance * 0.55f;
        if (roll < shade_th) kind = EnemyKind::Shade;
        else if (roll < shade_th + cfg.lancer_chance) kind = EnemyKind::Lancer;
        Vec3 p{};
        if (active_rifts_ > 0) {
            const Rift& r = rifts_[static_cast<size_t>(i % active_rifts_)];
            p = r.pos + Vec3{rand_range(-0.35f, 0.35f), 0.0f, rand_range(-0.35f, 0.35f)};
        } else {
            p = {rand_range(-5.0f, 5.0f), 0.0f, -6.0f};
        }
        spawn_enemy(kind, p, active_rifts_ > 0 ? (i % active_rifts_) : -1, 1.35f + 0.55f * static_cast<float>(i));
        engine_.renderer().particles().emit_burst({p.x, 1.1f, p.z}, 20u, {2.5f, 0.30f, 1.5f}, 1.5f, 5.0f, 0.09f, 0.7f);
    }
    (void)speed_scale;
    phase_ = Phase::Playing;
    round_time_ = 0.0f;
    invuln_ = std::max(invuln_, 0.8f);
}

void LunarLoomGame::finish_round() noexcept {
    if (phase_ != Phase::Playing) return;
    phase_ = Phase::RoundClear;
    phase_timer_ = 2.45f;
    round_banner_t_ = 0.0f;
    round_banner_duration_ = 2.3f;
    slowmo_ = 0.35f;
    slowmo_timer_ = 0.45f;

    for (auto& node : trail_) {
        destroy_entity(node.bar_ent);
        destroy_entity(node.joint_ent);
    }
    trail_.clear();
    weaving_ = false;

    for (auto& e : enemies_) {
        if (e.active) {
            kill_enemy(e, true, false);
        }
    }
    for (auto& r : rifts_) {
        if (r.active) {
            engine_.renderer().particles().emit_burst({r.pos.x, 1.3f, r.pos.z}, 46u, {2.2f, 0.35f, 1.6f}, 2.0f, 7.0f, 0.11f, 0.8f);
            r.active = false;
            set_visible(r.core, false);
            set_visible(r.shard_a, false);
            set_visible(r.shard_b, false);
            for (const EntityId h : r.halo) set_visible(h, false);
        }
    }
    for (const EntityId part : boss_ring_parts_) set_visible(part, false);

    const uint32_t time_bonus = static_cast<uint32_t>(std::max(0.0f, 125.0f - round_time_) * 4.0f);
    const uint32_t bonus = 650u + static_cast<uint32_t>(round_) * 450u +
                           static_cast<uint32_t>(std::max(0.0f, hp_)) * 2u + time_bonus;
    score_ += bonus;
    round_bonus_ = bonus;

    // Completion wave: every remaining tile blooms into lunar marble.
    tiles_purified_ = tiles_total_;
    for (auto& tile : tiles_) {
        const float dx = tile.center.x - player_pos_.x;
        const float dz = tile.center.z - player_pos_.z;
        tile.purified = true;
        tile.delay = std::sqrt(dx * dx + dz * dz) * 0.026f + 0.05f;
        tile.pulse = 0.0f;
    }

    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 1.0f, 13.5f, 1.05f, {1.0f, 0.80f, 0.44f}, 6.0f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.5f, 9.0f, 0.8f, {0.48f, 0.86f, 1.0f}, 2.8f);
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.3f, player_pos_.z}, 180u, {2.8f, 1.85f, 0.78f}, 3.0f, 11.0f, 0.11f, 1.15f);
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.3f, player_pos_.z}, 90u, {0.48f, 1.7f, 2.5f}, 2.0f, 8.0f, 0.09f, 0.95f);
    add_float_text("织章完成  +" + std::to_string(bonus), {player_pos_.x, 2.3f, player_pos_.z}, 1.25f, 1.0f, 0.86f, 0.55f);
    sky_flash_ = 1.5f;
    chromatic_ = 0.72f;
    shake_ = 0.62f;
    screen_shock_duration_ = 0.55f;
    screen_shock_t_ = 0.55f;
    screen_shock_u_ = 0.5f;
    screen_shock_v_ = 0.56f;
    js_sfx("roundClear", static_cast<double>(round_));
}

void LunarLoomGame::trigger_victory() noexcept {
    phase_ = Phase::Victory;
    victory_ = true;
    slowmo_ = 1.0f;
    slowmo_timer_ = 0.0f;
    rank_ = compute_rank();
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.4f, player_pos_.z}, 140u, {2.8f, 1.9f, 0.8f}, 3.0f, 11.0f, 0.11f, 1.4f);
    emit_ring({0.0f, 0.32f, 0.0f}, 1.5f, 15.5f, 1.4f, {1.0f, 0.82f, 0.46f}, 5.5f);
    emit_ring({0.0f, 0.32f, 0.0f}, 0.8f, 11.0f, 1.1f, {0.48f, 0.86f, 1.0f}, 2.5f);
    sky_flash_ = 1.4f;
    chromatic_ = 0.5f;
    js_set_music(4);
    js_sfx("victory", 0.0);
    if (!result_sent_) {
        send_result(true);
        result_sent_ = true;
    }
}

void LunarLoomGame::trigger_game_over() noexcept {
    if (phase_ == Phase::GameOver || phase_ == Phase::Victory) return;
    phase_ = Phase::GameOver;
    hp_ = 0.0f;
    slowmo_ = 0.55f;
    slowmo_timer_ = 0.5f;
    cancel_trail(false, true);
    chromatic_ = 1.15f;
    shake_ = 0.95f;
    damage_vignette_ = 1.0f;
    sky_flash_ = 0.35f;
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.2f, player_pos_.z}, 120u, {2.7f, 0.30f, 0.52f}, 2.5f, 10.0f, 0.11f, 1.0f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.8f, 9.0f, 0.8f, {1.0f, 0.25f, 0.36f}, 4.0f);
    js_set_music(0);
    js_sfx("defeat", 0.0);
    if (!result_sent_) {
        send_result(false);
        result_sent_ = true;
    }
}

void LunarLoomGame::update_attract(float dt) noexcept {
    attract_t_ += dt;
    const float a = attract_t_ * 0.40f;
    const Vec3 target{std::sin(a) * 7.2f, kPlayerStartY, std::sin(a * 2.0f) * 3.0f + 1.4f};
    const Vec3 next{std::sin(a + 0.08f) * 7.2f, kPlayerStartY, std::sin((a + 0.08f) * 2.0f) * 3.0f + 1.4f};
    player_pos_ = Vec3::lerp(player_pos_, target, std::min(1.0f, dt * 3.2f));
    const Vec3 tangent = xz(next - target);
    if (tangent.length_sq() > 1e-4f) {
        player_vel_ = tangent.normalized() * 5.5f;
    }

    attract_pulse_t_ -= dt;
    if (attract_pulse_t_ <= 0.0f) {
        attract_pulse_t_ = 0.20f;
        const int total = static_cast<int>(tiles_.size());
        for (int attempt = 0; attempt < 8; ++attempt) {
            const int idx = std::min(total - 1, static_cast<int>(rand01() * static_cast<float>(total)));
            if (idx >= 0 && tiles_[static_cast<size_t>(idx)].purified) {
                Tile& t = tiles_[static_cast<size_t>(idx)];
                if (t.pulse < 0.15f) {
                    t.pulse = 0.55f;
                    const bool cyan = t.variant != 0;
                    engine_.renderer().particles().emit_burst(
                        {t.center.x, 0.45f, t.center.z}, 2u,
                        cyan ? Vec3{0.55f, 1.85f, 2.4f} : Vec3{2.5f, 1.7f, 0.72f}, 0.5f, 2.2f, 0.075f, 0.7f);
                }
                break;
            }
        }
    }
}

// ======================= Player / weaving =======================

void LunarLoomGame::start_weave() noexcept {
    if (weaving_ || phase_ != Phase::Playing) return;
    int gx = 0, gz = 0;
    const int idx = world_to_cell(player_pos_.x, player_pos_.z, gx, gz);
    if (idx < 0) return;
    weaving_ = true;
    last_gx_ = gx;
    last_gz_ = gz;
    energy_regen_delay_ = 0.25f;
    trail_.clear();
    const Vec3 c = cell_center(gx, gz);
    const EntityId joint = spawn_box({c.x, 0.42f, c.z}, {0.42f, 0.28f, 0.42f}, {0.95f, 0.86f, 0.68f}, 0.14f, 0.3f,
                                     hdr_white(), Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785398f));
    trail_.push_back(TrailNode{gx, gz, EntityId::null(), joint});
    engine_.renderer().particles().emit_burst({c.x, 0.55f, c.z}, 10u, {0.45f, 1.55f, 2.4f}, 0.8f, 3.0f, 0.075f, 0.5f);
}

void LunarLoomGame::cancel_trail(bool severed, bool sparkle) noexcept {
    if (trail_.empty() && !weaving_) return;
    for (const auto& node : trail_) {
        const Vec3 c = cell_center(node.gx, node.gz);
        if (sparkle) {
            engine_.renderer().particles().emit_burst({c.x, 0.55f, c.z}, 3u, {0.42f, 1.45f, 2.25f}, 0.4f, 2.0f, 0.065f, 0.45f);
        }
        destroy_entity(node.bar_ent);
        destroy_entity(node.joint_ent);
    }
    trail_.clear();
    weaving_ = false;
    if (severed) {
        combo_ = 1;
        combo_timer_ = 0.0f;
        combo_flash_ = 0.0f;
        sever_ui_t_ = 1.5f;
        chromatic_ = std::max(chromatic_, 0.45f);
        shake_ = std::max(shake_, 0.34f);
        energy_ = std::max(8.0f, energy_ - 6.0f);
        add_float_text("织线断裂", {player_pos_.x, 1.6f, player_pos_.z}, 0.98f, 1.0f, 0.44f, 0.56f);
        js_sfx("cut", 0.0);
    }
}

void LunarLoomGame::trail_enter_cell(int gx, int gz) noexcept {
    if (!weaving_) return;
    const int idx = cell_index(gx, gz);
    if (idx < 0) return;
    if (gx == last_gx_ && gz == last_gz_) return;

    int hit = -1;
    const int count = static_cast<int>(trail_.size());
    for (int i = 0; i < count; ++i) {
        if (trail_[static_cast<size_t>(i)].gx == gx && trail_[static_cast<size_t>(i)].gz == gz) {
            hit = i;
            break;
        }
    }
    if (hit >= 0) {
        if (hit == count - 2 && count >= 2) {
            // Stepping back along the ribbon retracts its tail rather than severing it.
            const TrailNode back = trail_.back();
            destroy_entity(back.bar_ent);
            destroy_entity(back.joint_ent);
            trail_.pop_back();
            const Vec3 c = cell_center(trail_.back().gx, trail_.back().gz);
            engine_.renderer().particles().emit_burst({c.x, 0.55f, c.z}, 4u, {0.45f, 1.45f, 2.2f}, 0.4f, 1.6f, 0.06f, 0.4f);
            energy_ = std::min(kMaxEnergy, energy_ + kNodeCost * 0.6f);
            return;
        }
        if (hit == count - 1) return;
        close_loop(static_cast<size_t>(hit), gx, gz);
        return;
    }

    if (energy_ < kNodeCost) {
        cancel_trail(true, true);
        energy_warn_t_ = 1.6f;
        add_float_text("织线能量耗尽", {player_pos_.x, 1.6f, player_pos_.z}, 0.95f, 0.5f, 0.86f, 1.0f);
        return;
    }

    const Vec3 prev = cell_center(last_gx_, last_gz_);
    const Vec3 cur = cell_center(gx, gz);
    const bool along_z = (gz != last_gz_);
    const Vec3 bar_pos{(prev.x + cur.x) * 0.5f, 0.38f, (prev.z + cur.z) * 0.5f};
    const Vec3 bar_scale = along_z ? Vec3{0.29f, 0.22f, 2.03f} : Vec3{2.03f, 0.22f, 0.29f};
    const EntityId bar = spawn_box(bar_pos, bar_scale, {0.62f, 0.86f, 1.0f}, 0.16f, 0.25f, hdr_cyan());
    const EntityId joint = spawn_box({cur.x, 0.42f, cur.z}, {0.42f, 0.28f, 0.42f}, {0.95f, 0.86f, 0.68f}, 0.14f, 0.3f,
                                     hdr_white(), Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785398f));
    trail_.push_back(TrailNode{gx, gz, bar, joint});
    last_gx_ = gx;
    last_gz_ = gz;
    energy_ -= kNodeCost;
    energy_regen_delay_ = 0.28f;

    engine_.renderer().particles().emit_burst({cur.x, 0.55f, cur.z}, 2u, {0.50f, 1.55f, 2.4f}, 0.4f, 1.8f, 0.06f, 0.45f);
    if ((trail_.size() % 2u) == 0u) {
        js_sfx("weave", static_cast<double>(trail_.size()));
    }
    if (energy_ < 22.0f) {
        energy_warn_t_ = std::max(energy_warn_t_, 0.35f);
    }
}

void LunarLoomGame::advance_trail_to_cell(int tgx, int tgz) noexcept {
    for (int guard = 0; guard < 6 && weaving_; ++guard) {
        if (last_gx_ == tgx && last_gz_ == tgz) break;
        const int dx = (tgx > last_gx_) ? 1 : ((tgx < last_gx_) ? -1 : 0);
        const int dz = (tgz > last_gz_) ? 1 : ((tgz < last_gz_) ? -1 : 0);
        const bool x_first = (dx != 0);
        bool moved = false;
        for (int attempt = 0; attempt < 2 && !moved; ++attempt) {
            const bool use_x = (attempt == 0) ? x_first : !x_first;
            if (use_x && dx == 0) continue;
            if (!use_x && dz == 0) continue;
            const int nx = last_gx_ + (use_x ? dx : 0);
            const int nz = last_gz_ + (use_x ? 0 : dz);
            if (cell_index(nx, nz) < 0) continue;
            const int pgx = last_gx_;
            const int pgz = last_gz_;
            trail_enter_cell(nx, nz);
            moved = (last_gx_ != pgx || last_gz_ != pgz || !weaving_);
        }
        if (!moved) break;
    }
}

void LunarLoomGame::close_loop(size_t start_index, int cross_gx, int cross_gz) noexcept {
    (void)cross_gx;
    (void)cross_gz;
    const int trail_n = static_cast<int>(trail_.size());
    const int k = static_cast<int>(start_index);
    if (k < 0 || k >= trail_n) {
        cancel_trail(true, true);
        return;
    }
    const int n = trail_n - k;
    if (n < 3) {
        cancel_trail(true, true);
        return;
    }

    int pxs[kGridDim * 2 + 4]{};
    int pzs[kGridDim * 2 + 4]{};
    if (n > kGridDim * 2) {
        cancel_trail(true, true);
        return;
    }
    long area2 = 0;
    for (int i = 0; i < n; ++i) {
        pxs[i] = trail_[static_cast<size_t>(k + i)].gx;
        pzs[i] = trail_[static_cast<size_t>(k + i)].gz;
    }
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        area2 += static_cast<long>(pxs[i]) * static_cast<long>(pzs[j]) -
                 static_cast<long>(pxs[j]) * static_cast<long>(pzs[i]);
    }
    const float area_cells = std::fabs(static_cast<float>(area2)) * 0.5f;
    if (area_cells < 0.5f) {
        cancel_trail(true, true);
        add_float_text("回路过小", {player_pos_.x, 1.6f, player_pos_.z}, 0.92f, 0.72f, 0.85f, 1.0f);
        return;
    }

    bool claimed[kGridDim][kGridDim]{};
    for (int i = 0; i < n; ++i) {
        const int cx = pxs[i] + kGridHalf;
        const int cz = pzs[i] + kGridHalf;
        if (cell_in_bounds(pxs[i], pzs[i])) claimed[cz][cx] = true;
    }
    for (const auto& tile : tiles_) {
        if (claimed[tile.gz + kGridHalf][tile.gx + kGridHalf]) continue;
        if (point_in_poly(pxs, pzs, n, static_cast<float>(tile.gx), static_cast<float>(tile.gz))) {
            claimed[tile.gz + kGridHalf][tile.gx + kGridHalf] = true;
        }
    }

    // Claim tiles and compute ripple origin (the closure point).
    const Vec3 closure = cell_center(trail_[static_cast<size_t>(k)].gx, trail_[static_cast<size_t>(k)].gz);
    uint32_t new_count = 0;
    float max_radius = 2.4f;
    for (int i = 0; i < n; ++i) {
        const float dx = static_cast<float>(pxs[i]) * kTileSize - closure.x;
        const float dz = static_cast<float>(pzs[i]) * kTileSize - closure.z;
        max_radius = std::max(max_radius, std::sqrt(dx * dx + dz * dz) + 1.0f);
    }
    max_radius = std::min(max_radius, 12.0f);

    for (auto& tile : tiles_) {
        if (!claimed[tile.gz + kGridHalf][tile.gx + kGridHalf]) continue;
        if (!tile.purified) {
            tile.purified = true;
            const float dx = tile.center.x - closure.x;
            const float dz = tile.center.z - closure.z;
            tile.delay = std::sqrt(dx * dx + dz * dz) * 0.045f;
            tile.pulse = 0.0f;
            ++new_count;
            ++total_tiles_claimed_;
        } else {
            tile.pulse = std::max(tile.pulse, 0.30f);
        }
    }
    tiles_purified_ = std::min(tiles_total_, tiles_purified_ + new_count);
    if (new_count > 0) ++loops_closed_;

    // Combo & score.
    uint32_t gained = 0;
    const uint32_t base_combo = static_cast<uint32_t>(std::max(combo_, 1));
    if (new_count > 0) {
        if (combo_timer_ > 0.0f) combo_ = std::min(9, combo_ + 1);
        else combo_ = 1;
        combo_timer_ = 8.0f;
        combo_flash_ = 1.0f;
        max_combo_ = std::max(max_combo_, combo_);
        const uint32_t mult = static_cast<uint32_t>(combo_);
        uint32_t base = new_count * 20u * mult;
        int grade = 0;
        if (new_count >= 16u) { base += 320u * mult; grade = 2; }
        else if (new_count >= 9u) { base += 120u * mult; grade = 1; }
        score_ += base;
        gained += base;
        energy_ = std::min(kMaxEnergy, energy_ + 15.0f + 1.2f * static_cast<float>(new_count));
        if (grade == 2) add_float_text("巨大织环  +" + std::to_string(base), {closure.x, 1.9f, closure.z}, 1.32f, 1.0f, 0.84f, 0.46f);
        else if (grade == 1) add_float_text("完美闭环  +" + std::to_string(base), {closure.x, 1.9f, closure.z}, 1.16f, 1.0f, 0.87f, 0.58f);
        else add_float_text("+" + std::to_string(base), {closure.x, 1.75f, closure.z}, 1.02f + 0.045f * static_cast<float>(mult), 1.0f, 0.88f, 0.60f);
        if (combo_ > 1) {
            add_float_text("连织 ×" + std::to_string(combo_), {closure.x, 2.45f, closure.z}, 0.92f, 0.58f, 0.90f, 1.0f);
        }
    }

    // Vaporize enemies caught inside the woven region.
    for (auto& e : enemies_) {
        if (!e.active) continue;
        const int egx = static_cast<int>(std::lround(e.pos.x / kTileSize));
        const int egz = static_cast<int>(std::lround(e.pos.z / kTileSize));
        bool caught = false;
        if (cell_in_bounds(egx, egz) && claimed[egz + kGridHalf][egx + kGridHalf]) caught = true;
        else caught = point_in_poly(pxs, pzs, n, e.pos.x / kTileSize, e.pos.z / kTileSize);
        if (!caught) continue;
        const Vec3 ecenter{e.pos.x, e.height, e.pos.z};
        if (e.kind == EnemyKind::Sovereign) {
            const uint32_t dmg = 30u + 4u * base_combo;
            e.hp -= static_cast<float>(dmg);
            e.flash = 1.0f;
            e.stun = 1.35f;
            const Vec3 away = (xz(e.pos) - xz(closure)).normalized();
            e.knock = away * 6.0f;
            engine_.renderer().particles().emit_burst(ecenter, 120u, {2.9f, 0.35f, 1.75f}, 3.0f, 12.0f, 0.13f, 0.95f);
            emit_ring(e.pos, 1.0f, 7.5f, 0.55f, {1.0f, 0.4f, 0.82f}, 3.0f);
            if (e.hp <= 0.0f) {
                kill_enemy(e, true, true);
            } else {
                const uint32_t hit_score = 260u * base_combo;
                score_ += hit_score;
                add_float_text("蚀月受创  +" + std::to_string(hit_score), {e.pos.x, 3.2f, e.pos.z}, 1.05f, 1.0f, 0.52f, 0.76f);
                js_sfx("bossHit", 0.0);
            }
        } else {
            kill_enemy(e, true, true);
        }
    }

    // Shockwave rings + screen juice.
    emit_ring(closure, 0.75f, max_radius, 0.62f, {1.0f, 0.80f, 0.44f}, 4.8f + 0.35f * static_cast<float>(combo_));
    emit_ring(closure, max_radius * 0.35f, max_radius * 1.15f, 0.82f, {0.44f, 0.82f, 1.0f}, 2.4f);
    engine_.renderer().particles().emit_burst({closure.x, 1.1f, closure.z}, 110u, {2.8f, 1.85f, 0.78f}, 2.5f, 10.5f, 0.10f, 0.95f);
    engine_.renderer().particles().emit_burst({closure.x, 1.1f, closure.z}, 50u, {0.48f, 1.7f, 2.55f}, 2.0f, 8.0f, 0.085f, 0.85f);
    particle_shock_.center = {closure.x, 0.5f, closure.z};
    particle_shock_.radius = max_radius;
    particle_shock_.strength = 15.0f;
    float sx = 640.0f, sy = 380.0f;
    project_to_screen({closure.x, 0.4f, closure.z}, sx, sy);
    screen_shock_u_ = std::clamp(sx / kScreenW, 0.05f, 0.95f);
    screen_shock_v_ = std::clamp(sy / kScreenH, 0.05f, 0.95f);
    screen_shock_duration_ = 0.42f;
    screen_shock_t_ = 0.42f;
    chromatic_ = std::max(chromatic_, 0.30f + 0.07f * static_cast<float>(combo_) + (new_count >= 16u ? 0.28f : 0.0f));
    sky_flash_ = std::max(sky_flash_, 0.45f + std::min(0.40f, static_cast<float>(new_count) * 0.025f));
    shake_ = std::max(shake_, 0.26f + std::min(0.45f, static_cast<float>(new_count) * 0.022f));
    (void)gained;

    const bool still_holding = prev_fire_down_;
    for (auto& node : trail_) {
        destroy_entity(node.bar_ent);
        destroy_entity(node.joint_ent);
    }
    trail_.clear();
    weaving_ = false;
    if (tiles_purified_ >= tiles_total_) {
        // (defensive) an all-tile weave instantly completes the chapter.
    }

    const uint32_t target_count = static_cast<uint32_t>(std::ceil(round_config().target_ratio * static_cast<float>(tiles_total_)));
    if (tiles_purified_ >= target_count) {
        finish_round();
        return;
    }

    js_sfx("loop", static_cast<double>(combo_));
    if (still_holding && energy_ >= 22.0f) {
        start_weave();
    }
}

void LunarLoomGame::trigger_dash() noexcept {
    if (phase_ != Phase::Playing || dash_cd_ > 0.0f) return;
    Vec3 dir = dash_dir_;
    dir = player_facing_;
    if (dir.length_sq() < 0.01f) dir = {0.0f, 0.0f, -1.0f};
    dash_dir_ = dir.normalized();
    dash_t_ = kDashDuration;
    dash_cd_ = kDashCooldown;
    invuln_ = std::max(invuln_, 0.36f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.5f, 2.4f, 0.32f, {0.48f, 0.82f, 1.0f}, 1.2f);
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.1f, player_pos_.z - 0.2f}, 26u, {0.48f, 1.65f, 2.5f}, 1.5f, 5.5f, 0.085f, 0.55f);
    shake_ = std::max(shake_, 0.12f);
    js_sfx("dash", 0.0);
}

void LunarLoomGame::trigger_pulse() noexcept {
    if (phase_ != Phase::Playing || pulse_cd_ > 0.0f) return;
    pulse_cd_ = kPulseCooldown;
    invuln_ = std::max(invuln_, 0.30f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.8f, kPulseRadius, 0.50f, {0.45f, 0.84f, 1.0f}, 4.5f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.3f, kPulseRadius * 0.62f, 0.36f, {1.0f, 0.86f, 0.58f}, 1.8f);
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.2f, player_pos_.z}, 120u, {0.48f, 1.65f, 2.5f}, 2.5f, 9.0f, 0.095f, 0.65f);
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.2f, player_pos_.z}, 40u, {2.8f, 2.0f, 1.0f}, 1.5f, 6.0f, 0.08f, 0.55f);
    particle_shock_.center = {player_pos_.x, 0.5f, player_pos_.z};
    particle_shock_.radius = kPulseRadius;
    particle_shock_.strength = 18.0f;
    screen_shock_u_ = 0.5f;
    screen_shock_v_ = 0.56f;
    screen_shock_duration_ = 0.36f;
    screen_shock_t_ = 0.36f;
    chromatic_ = std::max(chromatic_, 0.30f);
    shake_ = std::max(shake_, 0.36f);
    sky_flash_ = std::max(sky_flash_, 0.25f);

    for (auto& e : enemies_) {
        if (!e.active) continue;
        const float reach = kPulseRadius + e.radius * 0.6f;
        if (dist_xz_sq(e.pos, player_pos_) > reach * reach) continue;
        const Vec3 dir = (xz(e.pos) - xz(player_pos_)).normalized();
        e.hp -= (e.kind == EnemyKind::Sovereign) ? 12.0f : 16.0f;
        e.flash = 1.0f;
        e.knock = dir * ((e.kind == EnemyKind::Sovereign) ? 4.5f : 14.0f);
        e.stun = (e.kind == EnemyKind::Sovereign) ? 0.45f : 0.36f;
        engine_.renderer().particles().emit_burst({e.pos.x, e.height, e.pos.z}, 26u, {0.8f, 1.5f, 2.4f}, 1.5f, 6.0f, 0.085f, 0.6f);
        if (e.hp <= 0.0f) {
            kill_enemy(e, false, true);
        }
    }
    js_sfx("pulse", 0.0);
}

void LunarLoomGame::hurt_player(float damage, const Vec3& from_dir) noexcept {
    if (invuln_ > 0.0f || dash_t_ > 0.0f || phase_ != Phase::Playing) return;
    if (autopilot_invincible_) return;
    hp_ = std::max(0.0f, hp_ - damage);
    ++hits_taken_;
    invuln_ = 1.25f;
    combo_ = 1;
    combo_timer_ = 0.0f;
    combo_flash_ = 0.0f;
    damage_vignette_ = 1.0f;
    chromatic_ = std::max(chromatic_, 0.95f);
    shake_ = std::max(shake_, 0.85f);
    sky_flash_ = std::max(sky_flash_, 0.40f);
    screen_shock_u_ = 0.5f;
    screen_shock_v_ = 0.56f;
    screen_shock_duration_ = 0.34f;
    screen_shock_t_ = 0.34f;
    player_vel_ = player_vel_ + from_dir * 10.5f;
    engine_.renderer().particles().emit_burst({player_pos_.x, 1.2f, player_pos_.z}, 64u, {2.9f, 0.32f, 0.48f}, 2.0f, 8.0f, 0.09f, 0.7f);
    emit_ring({player_pos_.x, 0.32f, player_pos_.z}, 0.4f, 3.6f, 0.36f, {1.0f, 0.30f, 0.38f}, 2.8f);
    add_float_text("-" + std::to_string(static_cast<int>(damage)), {player_pos_.x, 1.9f, player_pos_.z}, 1.16f, 1.0f, 0.38f, 0.42f);
    js_sfx("hit", static_cast<double>(damage));
    // Protective repulsion: nearby shades are hurled back so the player can breathe and re-weave.
    for (auto& e : enemies_) {
        if (!e.active || e.spawn_t > 0.0f) continue;
        if (dist_xz_sq(e.pos, player_pos_) > 5.2f * 5.2f) continue;
        const Vec3 away = (xz(e.pos) - xz(player_pos_)).normalized();
        e.knock = e.knock + away * 7.5f;
        e.stun = std::max(e.stun, (e.kind == EnemyKind::Sovereign) ? 0.20f : 0.36f);
        e.flash = std::max(e.flash, 0.6f);
    }
    if (hp_ <= 0.0f) {
        trigger_game_over();
    }
}

void LunarLoomGame::update_player(float dt, const platform::InputSnapshot& in) noexcept {
    const bool fire_down = (in.buttons_mask & platform::InputSnapshot::kBtnFire) != 0u;
    const bool fire_edge = fire_down && !prev_fire_down_;
    const bool pulse_pressed = (in.pressed_mask & platform::InputSnapshot::kBtnShockwave) != 0u;
    const bool dash_pressed = (in.pressed_mask & platform::InputSnapshot::kBtnDash) != 0u;

    dash_cd_ = std::max(0.0f, dash_cd_ - dt);
    pulse_cd_ = std::max(0.0f, pulse_cd_ - dt);
    invuln_ = std::max(0.0f, invuln_ - dt);
    if (combo_timer_ > 0.0f) {
        combo_timer_ -= dt;
        if (combo_timer_ <= 0.0f) {
            combo_timer_ = 0.0f;
            combo_ = 1;
        }
    }

    if (dash_pressed) trigger_dash();
    if (pulse_pressed) trigger_pulse();

    Vec3 mv{in.move_x, 0.0f, -in.move_y};
    if (mv.length_sq() > 1.0f) mv = mv.normalized();
    const bool has_move = mv.length_sq() > 0.01f;

    if (dash_t_ > 0.0f) {
        dash_t_ -= dt;
        player_vel_ = dash_dir_ * kDashSpeed;
        engine_.renderer().particles().emit_burst({player_pos_.x, 1.1f, player_pos_.z}, 3u, {0.48f, 1.6f, 2.45f}, 0.2f, 1.4f, 0.08f, 0.4f);
    } else {
        const Vec3 target_v = mv * kPlayerSpeed;
        const float k = std::min(1.0f, dt * 11.5f);
        player_vel_.x += (target_v.x - player_vel_.x) * k;
        player_vel_.z += (target_v.z - player_vel_.z) * k;
    }

    player_pos_.x += player_vel_.x * dt;
    player_pos_.z += player_vel_.z * dt;
    const float r2 = player_pos_.x * player_pos_.x + player_pos_.z * player_pos_.z;
    if (r2 > kPlayRadius * kPlayRadius) {
        const float r = std::sqrt(r2);
        const float s = kPlayRadius / r;
        player_pos_.x *= s;
        player_pos_.z *= s;
        const float nx = player_pos_.x / kPlayRadius;
        const float nz = player_pos_.z / kPlayRadius;
        const float vn = player_vel_.x * nx + player_vel_.z * nz;
        if (vn > 0.0f) {
            player_vel_.x -= nx * vn;
            player_vel_.z -= nz * vn;
        }
    }
    player_pos_.y = kPlayerStartY;

    if (has_move) {
        const Vec3 desired_facing = mv.normalized();
        player_facing_ = Vec3::lerp(player_facing_, desired_facing, std::min(1.0f, dt * 10.0f));
        if (player_facing_.length_sq() > 1e-4f) player_facing_ = player_facing_.normalized();
    }

    if (!weaving_) {
        if (energy_regen_delay_ > 0.0f) energy_regen_delay_ -= dt;
        else energy_ = std::min(kMaxEnergy, energy_ + kEnergyRegen * dt);
    }

    prev_fire_down_ = fire_down;

    if (!weaving_ && fire_edge && energy_ >= 16.0f) {
        start_weave();
    }
    if (weaving_) {
        if (!fire_down) {
            cancel_trail(false, true);
        } else {
            int gx = 0, gz = 0;
            const int idx = world_to_cell(player_pos_.x, player_pos_.z, gx, gz);
            if (idx >= 0) {
                advance_trail_to_cell(gx, gz);
            }
        }
    }
}

void LunarLoomGame::update_playing(float dt, const platform::InputSnapshot& in) noexcept {
    round_time_ += dt;
    update_player(dt, in);
    if (phase_ != Phase::Playing) return;
    update_rifts(dt);
    if (phase_ != Phase::Playing) return;
    update_enemies(dt);
}

// ======================= Rifts & enemies =======================

uint32_t LunarLoomGame::pick_random_dark_cell(float min_dist_from_player, float min_dist_from_others,
                                              int& out_gx, int& out_gz) noexcept {
    for (int attempt = 0; attempt < 96; ++attempt) {
        const int gx = static_cast<int>(rand01() * static_cast<float>(kGridDim)) - kGridHalf;
        const int gz = static_cast<int>(rand01() * static_cast<float>(kGridDim)) - kGridHalf;
        const int idx = cell_index(gx, gz);
        if (idx < 0) continue;
        if (tiles_[static_cast<size_t>(idx)].purified) continue;
        const Vec3 c = cell_center(gx, gz);
        if (dist_xz_sq(c, player_pos_) < min_dist_from_player * min_dist_from_player) continue;
        bool too_close = false;
        for (const auto& r : rifts_) {
            if (!r.active) continue;
            if (std::fabs(r.pos.x - c.x) < 0.01f && std::fabs(r.pos.z - c.z) < 0.01f) continue;
            if (dist_xz_sq(c, r.pos) < min_dist_from_others * min_dist_from_others) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;
        out_gx = gx;
        out_gz = gz;
        return 1;
    }
    // Relaxed fallback: any dark cell farthest from the player.
    float best = -1.0f;
    uint32_t found = 0;
    for (const auto& tile : tiles_) {
        if (tile.purified) continue;
        const float total = dist_xz_sq(tile.center, player_pos_);
        if (total > best) {
            best = total;
            out_gx = tile.gx;
            out_gz = tile.gz;
            found = 1;
        }
    }
    return found;
}

void LunarLoomGame::relocate_rift(Rift& rift) noexcept {
    const Vec3 old = rift.pos;
    int gx = 0, gz = 0;
    if (pick_random_dark_cell(4.8f, 4.2f, gx, gz) == 0) {
        // No dark cells remain; deactivate quietly.
        rift.active = false;
        set_visible(rift.core, false);
        set_visible(rift.shard_a, false);
        set_visible(rift.shard_b, false);
        for (const EntityId h : rift.halo) set_visible(h, false);
        return;
    }
    engine_.renderer().particles().emit_burst({old.x, 1.2f, old.z}, 44u, {2.3f, 0.34f, 1.65f}, 1.8f, 6.0f, 0.10f, 0.7f);
    emit_ring(old, 0.4f, 3.0f, 0.35f, {0.9f, 0.28f, 1.0f}, 1.8f);
    rift.gx = gx;
    rift.gz = gz;
    rift.pos = cell_center(gx, gz);
    rift.spawn_cd = std::max(rift.spawn_cd, 1.3f);
    rift.flash = 1.0f;
    engine_.renderer().particles().emit_burst({rift.pos.x, 1.2f, rift.pos.z}, 30u, {2.3f, 0.34f, 1.65f}, 1.2f, 4.5f, 0.10f, 0.65f);
    js_sfx("relocate", 0.0);
}

void LunarLoomGame::update_rifts(float dt) noexcept {
    const RoundConfig& cfg = round_config();
    for (auto& r : rifts_) {
        if (!r.active) continue;
        r.flash = std::max(0.0f, r.flash - dt * 2.1f);
        const int idx = cell_index(r.gx, r.gz);
        if (idx >= 0 && tiles_[static_cast<size_t>(idx)].purified) {
            relocate_rift(r);
            if (!r.active) continue;
        }
        r.spawn_cd -= dt;
        if (r.spawn_cd <= 0.0f) {
            if (count_alive_enemies() < static_cast<uint32_t>(cfg.max_enemies)) {
                const float roll = rand01();
                EnemyKind kind = EnemyKind::Wisp;
                if (roll < cfg.shade_chance) kind = EnemyKind::Shade;
                else if (roll < cfg.shade_chance + cfg.lancer_chance) kind = EnemyKind::Lancer;
                const int rift_idx = static_cast<int>(&r - rifts_.data());
                const Vec3 p{r.pos.x + rand_range(-0.35f, 0.35f), 0.0f, r.pos.z + rand_range(-0.35f, 0.35f)};
                spawn_enemy(kind, p, rift_idx, 0.85f);
                r.flash = 1.0f;
                r.spawn_cd = cfg.spawn_interval * rand_range(0.82f, 1.16f);
                engine_.renderer().particles().emit_burst({r.pos.x, 1.3f, r.pos.z}, 28u, {2.6f, 0.32f, 1.55f}, 1.5f, 5.5f, 0.10f, 0.7f);
                js_sfx("spawn", 0.0);
            } else {
                r.spawn_cd = 0.7f;
            }
        }
        if (rand01() < dt * 5.5f) {
            engine_.renderer().particles().emit_burst({r.pos.x + rand_range(-0.4f, 0.4f), 1.1f, r.pos.z + rand_range(-0.4f, 0.4f)},
                                                      1u, {1.95f, 0.32f, 1.65f}, 0.2f, 1.2f, 0.07f, 0.7f);
        }
    }
}

LunarLoomGame::Enemy* LunarLoomGame::find_free_enemy_slot() noexcept {
    for (auto& e : enemies_) {
        if (!e.active) return &e;
    }
    return nullptr;
}

LunarLoomGame::Enemy* LunarLoomGame::find_boss() noexcept {
    for (auto& e : enemies_) {
        if (e.active && e.kind == EnemyKind::Sovereign) return &e;
    }
    return nullptr;
}

void LunarLoomGame::spawn_enemy(EnemyKind kind, const Vec3& pos, int rift_index, float spawn_delay) noexcept {
    Enemy* slot = find_free_enemy_slot();
    if (!slot) return;
    Enemy& e = *slot;
    e = Enemy{};
    e.kind = kind;
    e.active = true;
    e.pos = pos;
    e.pos.y = 0.0f;
    const float r = std::sqrt(e.pos.x * e.pos.x + e.pos.z * e.pos.z);
    const float max_r = 14.2f;
    if (r > max_r) {
        e.pos.x *= max_r / r;
        e.pos.z *= max_r / r;
    }
    e.phase = rand01() * kTwoPi;
    e.seed = rand01();
    e.spawn_t = std::max(0.1f, spawn_delay);
    e.flash = 0.35f;
    e.cut_cd = 0.8f;
    e.ember_t = rand_range(0.05f, 0.35f);
    e.extra_phase = {rand01() * kTwoPi, rand01() * kTwoPi, rand01() * kTwoPi};

    const float scale = round_config().speed_scale;
    Vec3 body_col{0.08f, 0.05f, 0.15f};
    Vec3 body_em{0.35f, 0.08f, 0.5f};
    Vec3 eye_em = hdr_magenta();
    float eye_s = 0.42f;
    if (kind == EnemyKind::Wisp) {
        e.hp = e.max_hp = 16.0f; e.radius = 0.78f; e.speed = 3.45f * scale; e.height = 1.02f;
        body_col = {0.075f, 0.04f, 0.14f}; body_em = {0.35f, 0.08f, 0.55f}; eye_em = Vec3{3.3f, 0.30f, 1.55f};
    } else if (kind == EnemyKind::Lancer) {
        e.hp = e.max_hp = 28.0f; e.radius = 0.80f; e.speed = 4.60f * scale; e.height = 1.10f;
        e.lunge_cd = rand_range(1.8f, 3.0f); e.lunge_t = 0.0f;
        body_col = {0.12f, 0.04f, 0.06f}; body_em = {0.55f, 0.10f, 0.08f}; eye_em = Vec3{3.9f, 0.88f, 0.34f}; eye_s = 0.40f;
    } else if (kind == EnemyKind::Shade) {
        e.hp = e.max_hp = 46.0f; e.radius = 1.05f; e.speed = 3.10f * scale; e.height = 1.26f;
        body_col = {0.06f, 0.035f, 0.15f}; body_em = {0.38f, 0.10f, 0.75f}; eye_em = Vec3{1.95f, 0.42f, 3.25f}; eye_s = 0.52f;
    } else {
        e.hp = e.max_hp = 122.0f; e.radius = 1.85f; e.speed = 2.55f * scale; e.height = 2.35f;
        e.corrupt_cd = 7.5f;
        body_col = {0.055f, 0.03f, 0.10f}; body_em = {0.5f, 0.08f, 0.62f}; eye_em = Vec3{4.1f, 0.32f, 1.72f}; eye_s = 1.02f;
    }

    const Vec3 c{e.pos.x, e.height, e.pos.z};
    e.body = spawn_box(c, {0.85f, 1.0f, 0.85f}, body_col, 0.22f, 0.5f, body_em, Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785f));
    e.eye = spawn_box(c, {eye_s, eye_s, eye_s}, {1.0f, 0.6f, 0.84f}, 0.15f, 0.2f, eye_em, Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785f));
    e.lunge_t = 0.0f;
    if (kind == EnemyKind::Wisp) {
        for (int k = 0; k < 2; ++k) {
            e.extra[static_cast<size_t>(k)] = spawn_box(c, {0.20f, 0.34f, 0.20f}, {0.30f, 0.10f, 0.42f}, 0.18f, 0.4f,
                                                        {1.85f, 0.28f, 1.45f}, Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785f));
        }
    } else if (kind == EnemyKind::Lancer) {
        const int extras = 2;
        for (int k = 0; k < extras; ++k) {
            e.extra[static_cast<size_t>(k)] = spawn_box(c, {0.16f, 0.42f, 0.95f}, body_col, 0.2f, 0.5f, {2.2f, 0.52f, 0.20f});
        }
    } else if (kind == EnemyKind::Shade || kind == EnemyKind::Sovereign) {
        for (int k = 0; k < 3; ++k) {
            const float s = (kind == EnemyKind::Sovereign) ? 0.8f : 0.32f;
            e.extra[static_cast<size_t>(k)] = spawn_box(c, {s, s * 1.3f, s},
                                                        (kind == EnemyKind::Sovereign && k == 0) ? Vec3{0.9f, 0.72f, 0.4f} : body_col,
                                                        0.16f, 0.5f,
                                                        (kind == EnemyKind::Sovereign && k == 0) ? Vec3{2.5f, 1.55f, 0.6f} : Vec3{2.1f, 0.35f, 2.0f},
                                                        Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.785f));
        }
    }
    (void)rift_index;
}

void LunarLoomGame::kill_enemy(Enemy& e, bool by_loop, bool award_score) noexcept {
    if (!e.active) return;
    const Vec3 c{e.pos.x, e.height, e.pos.z};
    if (e.kind == EnemyKind::Sovereign) {
        engine_.renderer().particles().emit_burst(c, 380u, {2.9f, 0.32f, 1.75f}, 3.0f, 13.0f, 0.14f, 1.3f);
        engine_.renderer().particles().emit_burst(c, 200u, {2.9f, 1.95f, 0.82f}, 2.2f, 10.0f, 0.11f, 1.1f);
        engine_.renderer().particles().emit_burst(c, 120u, {0.48f, 1.7f, 2.5f}, 2.0f, 8.0f, 0.10f, 0.9f);
        emit_ring(e.pos, 1.2f, 13.0f, 1.0f, {1.0f, 0.38f, 0.82f}, 5.0f);
        emit_ring(e.pos, 0.8f, 9.0f, 0.8f, {1.0f, 0.8f, 0.42f}, 3.0f);
        sky_flash_ = std::max(sky_flash_, 1.25f);
        chromatic_ = std::max(chromatic_, 0.85f);
        shake_ = std::max(shake_, 0.85f);
        screen_shock_u_ = 0.5f; screen_shock_v_ = 0.54f;
        screen_shock_duration_ = 0.5f; screen_shock_t_ = 0.5f;
        if (award_score) {
            const uint32_t bonus = 1600u * static_cast<uint32_t>(std::max(combo_, 1));
            score_ += bonus;
            add_float_text("蚀月君主 · 封印  +" + std::to_string(bonus), {e.pos.x, 3.4f, e.pos.z}, 1.32f, 1.0f, 0.84f, 0.48f);
            js_sfx("bossDown", 0.0);
        }
    } else {
        Vec3 col = {2.7f, 0.32f, 1.5f};
        Vec3 col2 = {2.4f, 1.6f, 0.7f};
        uint32_t count = 44u;
        if (e.kind == EnemyKind::Lancer) { col = {2.9f, 0.72f, 0.28f}; col2 = {2.6f, 1.9f, 0.8f}; count = 48u; }
        else if (e.kind == EnemyKind::Shade) { col = {1.9f, 0.42f, 2.9f}; col2 = {2.3f, 1.5f, 0.72f}; count = 86u; }
        engine_.renderer().particles().emit_burst(c, count, col, 2.0f, 8.0f, 0.10f, 0.8f);
        engine_.renderer().particles().emit_burst(c, count / 2u, col2, 1.6f, 6.0f, 0.085f, 0.7f);
        emit_ring(e.pos, 0.4f, 2.9f, 0.34f, {1.0f, 0.42f, 0.72f}, 1.4f);
        if (award_score) {
            const uint32_t bonus = (by_loop ? 110u : 45u) * static_cast<uint32_t>(std::max(combo_, 1));
            score_ += bonus;
            add_float_text("+" + std::to_string(bonus), {e.pos.x, 1.9f, e.pos.z}, 0.90f, 1.0f, 0.62f, 0.82f);
        }
    }
    ++enemies_slain_;
    destroy_entity(e.body);
    destroy_entity(e.eye);
    for (auto& ex : e.extra) {
        destroy_entity(ex);
        ex = EntityId::null();
    }
    e.body = EntityId::null();
    e.eye = EntityId::null();
    e.active = false;
    e.hp = 0.0f;
}

void LunarLoomGame::boss_corrupt_pulse(Enemy& boss) noexcept {
    if (!boss.active) return;
    int best[kGridDim * kGridDim]{};
    float best_d[kGridDim * kGridDim]{};
    int count = 0;
    for (size_t i = 0; i < tiles_.size(); ++i) {
        const Tile& tile = tiles_[i];
        if (!tile.purified) continue;
        const float dx = tile.center.x - boss.pos.x;
        const float dz = tile.center.z - boss.pos.z;
        const float d2 = dx * dx + dz * dz;
        if (d2 > 6.9f * 6.9f) continue;
        if (d2 < 2.3f * 2.3f) continue; // keep a small crater around itself to stay on dark ground
        best[count] = static_cast<int>(i);
        best_d[count] = d2;
        ++count;
    }
    // Select up to 5 closest purified tiles.
    const int take = std::min(count, 5);
    for (int a = 0; a < take; ++a) {
        int m = a;
        for (int b = a + 1; b < count; ++b) {
            if (best_d[b] < best_d[m]) m = b;
        }
        if (m != a) {
            std::swap(best[a], best[m]);
            std::swap(best_d[a], best_d[m]);
        }
    }
    int corrupted = 0;
    for (int a = 0; a < take; ++a) {
        Tile& tile = tiles_[static_cast<size_t>(best[a])];
        if (!tile.purified) continue;
        tile.purified = false;
        tile.delay = 0.0f;
        tile.pulse = 0.65f;
        ++corrupted;
        if (tiles_purified_ > 0) --tiles_purified_;
        engine_.renderer().particles().emit_burst({tile.center.x, 0.6f, tile.center.z}, 12u, {2.4f, 0.25f, 1.65f}, 1.2f, 4.8f, 0.085f, 0.7f);
    }
    emit_ring(boss.pos, 1.0f, 7.2f, 0.58f, {0.92f, 0.24f, 0.86f}, 3.4f);
    chromatic_ = std::max(chromatic_, 0.5f);
    shake_ = std::max(shake_, 0.42f);
    if (corrupted > 0) {
        add_float_text("月蚀侵蚀", {boss.pos.x, 3.0f, boss.pos.z}, 1.05f, 1.0f, 0.36f, 0.70f);
    }
    js_sfx("corrupt", 0.0);
}

void LunarLoomGame::update_enemies(float dt) noexcept {
    const RoundConfig& cfg = round_config();
    const float speed_scale = cfg.speed_scale;

    for (auto& e : enemies_) {
        if (!e.active) continue;
        if (e.spawn_t > 0.0f) {
            e.spawn_t -= dt;
            continue;
        }
        e.phase += dt * 0.6f;
        e.flash = std::max(0.0f, e.flash - dt * 4.2f);
        e.cut_cd = std::max(0.0f, e.cut_cd - dt);
        if (e.ember_t > 0.0f) e.ember_t -= dt;

        int gx = 0, gz = 0;
        const int tidx = world_to_cell(e.pos.x, e.pos.z, gx, gz);
        const bool on_pure = tidx >= 0 && tiles_[static_cast<size_t>(tidx)].purified;
        if (on_pure) {
            const float burn = (e.kind == EnemyKind::Sovereign) ? 9.0f : 26.0f;
            e.hp -= burn * dt;
            e.burn_t = 0.22f;
            if (rand01() < dt * 8.0f) {
                engine_.renderer().particles().emit_burst({e.pos.x, e.height, e.pos.z}, 1u,
                                                          (e.kind == EnemyKind::Sovereign) ? Vec3{2.7f, 0.4f, 1.7f} : Vec3{2.3f, 1.5f, 0.7f},
                                                          0.2f, 1.5f, 0.07f, 0.5f);
            }
            if (e.hp <= 0.0f) {
                kill_enemy(e, false, true);
                continue;
            }
        } else {
            e.burn_t = std::max(0.0f, e.burn_t - dt);
        }

        if (e.kind == EnemyKind::Sovereign) {
            e.corrupt_cd -= dt;
            if (e.corrupt_cd <= 0.0f) {
                boss_corrupt_pulse(e);
                e.corrupt_cd = 6.8f;
            }
        }

        const Vec3 to_p{player_pos_.x - e.pos.x, 0.0f, player_pos_.z - e.pos.z};
        const float dist = std::sqrt(to_p.x * to_p.x + to_p.z * to_p.z);
        const Vec3 dir = (dist > 0.001f) ? (to_p * (1.0f / dist)) : Vec3{0.0f, 0.0f, -1.0f};
        const Vec3 perp{-dir.z, 0.0f, dir.x};

        if (e.stun > 0.0f) {
            e.stun -= dt;
            e.vel = e.vel * std::max(0.0f, 1.0f - dt * 6.0f);
            e.lunge_t = 0.0f;
        } else {
            Vec3 desired = dir;
            float spd = e.speed;
            float accel = 4.2f;
            if (e.kind == EnemyKind::Wisp) {
                desired = dir + perp * (std::sin(overall_clock_ * 1.9f + e.seed * kTwoPi) * 0.38f);
            } else if (e.kind == EnemyKind::Lancer) {
                if (e.lunge_t > 0.0f) {
                    e.lunge_t -= dt;
                    desired = e.lunge_dir;
                    spd = 13.5f * speed_scale;
                    accel = 10.0f;
                } else {
                    e.lunge_cd -= dt;
                    if (e.lunge_cd <= 0.0f && dist < 13.0f) {
                        e.lunge_cd = rand_range(2.5f, 3.9f);
                        e.lunge_t = 0.36f;
                        e.lunge_dir = dir;
                        e.flash = std::max(e.flash, 0.75f);
                        emit_ring(e.pos, 0.3f, 1.8f, 0.3f, {1.0f, 0.36f, 0.22f}, 1.2f);
                    }
                    desired = dir + perp * (std::sin(overall_clock_ * 1.4f + e.seed * kTwoPi) * 0.32f);
                }
            } else if (e.kind == EnemyKind::Shade) {
                desired = dir + perp * (std::sin(overall_clock_ * 1.05f + e.seed * kTwoPi) * 0.22f);
            } else {
                desired = dir;
            }

            if (on_pure && e.kind != EnemyKind::Sovereign && dist > 2.6f) {
                Vec3 best_c{};
                float best_d = 1e9f;
                bool found = false;
                for (const auto& tile : tiles_) {
                    if (tile.purified) continue;
                    const float d2 = dist_xz_sq(tile.center, e.pos);
                    if (d2 < best_d) {
                        best_d = d2;
                        best_c = tile.center;
                        found = true;
                    }
                }
                if (found) {
                    const Vec3 to_dark = xz(best_c - e.pos);
                    const float dl = to_dark.length();
                    if (dl > 0.05f) {
                        desired = desired.normalized() * 0.55f + (to_dark * (1.0f / dl)) * 1.35f;
                    }
                }
            }
            if (desired.length_sq() > 1e-4f) desired = desired.normalized();
            if (on_pure && e.kind != EnemyKind::Sovereign) spd *= 0.62f;
            if (dist < 1.05f && e.kind != EnemyKind::Lancer) spd *= 0.45f;
            const Vec3 target_v = desired * spd;
            e.vel = e.vel + (target_v - e.vel) * std::min(1.0f, dt * accel);
        }

        e.pos.x += (e.vel.x + e.knock.x) * dt;
        e.pos.z += (e.vel.z + e.knock.z) * dt;
        e.knock = e.knock * std::max(0.0f, 1.0f - dt * 5.4f);

        const float max_r = 14.35f - std::max(0.0f, e.radius - 0.8f) * 0.25f;
        const float r2 = e.pos.x * e.pos.x + e.pos.z * e.pos.z;
        if (r2 > max_r * max_r) {
            const float r = std::sqrt(r2);
            e.pos.x *= max_r / r;
            e.pos.z *= max_r / r;
        }

        if (e.ember_t <= 0.0f) {
            e.ember_t = rand_range(0.20f, 0.42f);
            Vec3 col = {1.85f, 0.28f, 1.35f};
            if (e.kind == EnemyKind::Lancer) col = {2.25f, 0.55f, 0.22f};
            else if (e.kind == EnemyKind::Shade) col = {1.35f, 0.34f, 2.25f};
            engine_.renderer().particles().emit_burst({e.pos.x + rand_range(-0.2f, 0.2f), e.height + 0.1f, e.pos.z + rand_range(-0.2f, 0.2f)},
                                                      1u, col, 0.15f, 1.1f, 0.065f, 0.55f);
        }

        // Enemies slicing the active ribbon with their bodies sever it.
        if (!autopilot_invincible_ && weaving_ && e.cut_cd <= 0.0f && trail_.size() >= 2u) {
            const float cut_r = 0.46f + e.radius * 0.48f;
            for (size_t ti = 1; ti < trail_.size(); ++ti) {
                const Vec3 c = cell_center(trail_[ti].gx, trail_[ti].gz);
                if (dist_xz_sq(c, e.pos) < cut_r * cut_r) {
                    const Vec3 away = (xz(e.pos) - xz(c)).normalized();
                    cancel_trail(true, true);
                    e.cut_cd = 1.4f;
                    e.knock = away * 8.5f;
                    engine_.renderer().particles().emit_burst({e.pos.x, e.height, e.pos.z}, 36u, {2.6f, 0.34f, 1.55f},
                                                              1.8f, 6.5f, 0.09f, 0.7f);
                    break;
                }
            }
        }
    }

    // Soft separation so enemies never stack into a single blob.
    for (size_t i = 0; i < enemies_.size(); ++i) {
        Enemy& a = enemies_[i];
        if (!a.active || a.spawn_t > 0.0f) continue;
        for (size_t j = i + 1; j < enemies_.size(); ++j) {
            Enemy& b = enemies_[j];
            if (!b.active || b.spawn_t > 0.0f) continue;
            Vec3 d = xz(a.pos - b.pos);
            const float dl = d.length();
            const float min_d = (a.radius + b.radius) * 0.92f;
            if (dl < min_d && dl > 0.001f) {
                const Vec3 push = d * ((min_d - dl) * 0.5f / dl);
                const bool a_boss = a.kind == EnemyKind::Sovereign;
                const bool b_boss = b.kind == EnemyKind::Sovereign;
                if (a_boss && !b_boss) { b.pos.x -= push.x * 1.8f; b.pos.z -= push.z * 1.8f; }
                else if (b_boss && !a_boss) { a.pos.x += push.x * 1.8f; a.pos.z += push.z * 1.8f; }
                else { a.pos.x += push.x; a.pos.z += push.z; b.pos.x -= push.x; b.pos.z -= push.z; }
            }
        }
    }

    // Contact damage with invulnerability window.
    if (phase_ == Phase::Playing && invuln_ <= 0.0f && dash_t_ <= 0.0f) {
        for (auto& e : enemies_) {
            if (!e.active || e.spawn_t > 0.0f) continue;
            const float reach = e.radius + 0.58f;
            if (dist_xz_sq(e.pos, player_pos_) > reach * reach) continue;
            float dmg = 12.0f;
            if (e.kind == EnemyKind::Lancer) dmg = 16.0f;
            else if (e.kind == EnemyKind::Shade) dmg = 20.0f;
            else if (e.kind == EnemyKind::Sovereign) dmg = 28.0f;
            const Vec3 away = (xz(player_pos_) - xz(e.pos)).normalized();
            const Vec3 hit_dir = (away.length_sq() > 0.01f) ? away : Vec3{0.0f, 0.0f, 1.0f};
            hurt_player(dmg, hit_dir);
            e.knock = hit_dir * -8.0f;
            e.flash = 0.8f;
            if (e.kind != EnemyKind::Sovereign) e.stun = 0.25f;
            if (phase_ != Phase::Playing) break;
            break;
        }
    }
}

// ======================= Headless autopilot input =======================

platform::InputSnapshot LunarLoomGame::compute_autopilot_input() noexcept {
    platform::InputSnapshot in{};
    if (phase_ != Phase::Playing) return in;
    if (auto_last_round_ != round_) {
        auto_last_round_ = round_;
        auto_stage_ = 0;
        auto_loop_idx_ = 0;
        auto_waypoint_ = 0;
        auto_last_loops_ = loops_closed_;
    }
    if (loops_closed_ != auto_last_loops_) {
        auto_last_loops_ = loops_closed_;
        auto_stage_ = 0;
        auto_loop_idx_ = (auto_loop_idx_ + 1) % 9;
        auto_waypoint_ = 0;
    }
    const AutoLoop& lp = kAutoLoops[auto_loop_idx_ % 9];
    const int cx[4] = {lp.x0, lp.x1, lp.x1, lp.x0};
    const int cz[4] = {lp.z0, lp.z0, lp.z1, lp.z1};

    // If the ribbon was severed or ran dry mid-loop, walk back to the start corner and retry.
    if (auto_stage_ == 1 && !weaving_) {
        auto_stage_ = 0;
        auto_waypoint_ = 0;
    }

    if (auto_stage_ == 0) {
        const Vec3 target = cell_center(cx[0], cz[0]);
        const Vec3 d{target.x - player_pos_.x, 0.0f, target.z - player_pos_.z};
        const float dist = d.length();
        if (dist < 0.62f && energy_ >= 24.0f) {
            auto_stage_ = 1;
            auto_waypoint_ = 1;
            in.buttons_mask |= platform::InputSnapshot::kBtnFire;
            in.pressed_mask |= platform::InputSnapshot::kBtnFire;
        } else if (dist > 0.001f) {
            const float throttle = std::clamp(dist / 2.2f, 0.16f, 1.0f);
            in.move_x = (d.x / dist) * throttle;
            in.move_y = -(d.z / dist) * throttle;
        }
        return in;
    }

    // Weaving: hold fire and walk the rectangle clockwise, returning to the start cell.
    in.buttons_mask |= platform::InputSnapshot::kBtnFire;
    const Vec3 target = cell_center(cx[auto_waypoint_], cz[auto_waypoint_]);
    const Vec3 d{target.x - player_pos_.x, 0.0f, target.z - player_pos_.z};
    const float dist = d.length();
    if (dist < 0.72f) {
        auto_waypoint_ = (auto_waypoint_ + 1) % 4;
    }
    const Vec3 nt = cell_center(cx[auto_waypoint_], cz[auto_waypoint_]);
    const Vec3 nd{nt.x - player_pos_.x, 0.0f, nt.z - player_pos_.z};
    const float ndist = nd.length();
    if (ndist > 0.001f) {
        const float throttle = std::clamp(ndist / 2.4f, 0.18f, 1.0f);
        in.move_x = (nd.x / ndist) * throttle;
        in.move_y = -(nd.z / ndist) * throttle;
    }
    return in;
}

} // namespace moonlite::lunar_loom
