#include "core_breach_game.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace moonlite::core_breach {

namespace {

constexpr float kZone1MaxZ = 6.0f;
constexpr float kZone1MinZ = -24.0f;
constexpr float kZone2MinZ = -64.0f;
constexpr float kZone3MinZ = -104.0f;
constexpr float kZone4MinZ = -148.0f;

float dist2_xz(const Vec3& a, const Vec3& b) noexcept {
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return dx * dx + dz * dz;
}

const char* zone_name(ZoneId z) noexcept {
    switch (z) {
        case ZoneId::EntryHall: return "Z1: ENTRY HALL";
        case ZoneId::SwarmCorridor: return "Z2: SWARM CORRIDOR";
        case ZoneId::BlackoutPowerRoom: return "Z3: BLACKOUT POWER";
        case ZoneId::CoreBrainArena: return "Z4: CORE BRAIN BOSS";
        case ZoneId::Victory: return "CORE BREACHED!";
    }
    return "UNKNOWN";
}

const char* weapon_name(WeaponType w) noexcept {
    switch (w) {
        case WeaponType::PlasmaRifle: return "PLASMA";
        case WeaponType::PiercingLaser: return "LASER";
        case WeaponType::ScatterShotgun: return "SHOTGUN";
    }
    return "PLASMA";
}

} // namespace

EntityId CoreBreachGame::spawn_box(const Vec3& pos, const Vec3& scale, const Vec3& color,
                                   float roughness, float metallic, const Vec3& emissive) noexcept {
    auto& w = engine_.world();
    const EntityId e = w.spawn();
    w.add_component(e, Transform{pos, Quat::identity(), scale, 1});
    w.add_component(e, WorldTransform{});
    w.add_component(e, MeshRenderer{1, 1, 1});
    w.add_component(e, RenderMaterial{color, roughness, emissive, metallic});
    return e;
}

void CoreBreachGame::initialize() noexcept {
    // Register HDR overlay callback so GPU Swarm, GPU Particles, and GPU Bullets
    // execute directly inside PbrIblForwardPlus before SSR + Neon Bloom + ACES!
    engine_.renderer().set_hdr_overlay_callback(
        [this](rhi::RhiDevice& dev,
               rhi::RhiTextureHandle hdr_tex,
               rhi::RhiTextureHandle depth_tex,
               const Mat4& vp,
               const Vec3& cam_right,
               const Vec3& cam_up) {
            const float sim_dt = last_dt_ * engine_.time_scale();
            const float min_z = (telemetry_.current_zone == ZoneId::SwarmCorridor) ? kZone2MinZ
                              : (telemetry_.current_zone == ZoneId::CoreBrainArena) ? kZone4MinZ
                              : kZone4MinZ;
            const float max_z = (telemetry_.current_zone == ZoneId::SwarmCorridor) ? kZone1MinZ
                              : (telemetry_.current_zone == ZoneId::CoreBrainArena) ? kZone3MinZ
                              : kZone1MaxZ;
            const float half_w = (telemetry_.current_zone == ZoneId::CoreBrainArena) ? 20.0f : 13.5f;

            auto& ren = engine_.renderer();
            ren.swarm().step_and_render(
                dev, hdr_tex, depth_tex, vp, engine_.camera().position, player_pos_,
                ren.scene_fx().dir_light_dir,
                -half_w, half_w, min_z, max_z,
                active_sw_, 65.0f, telemetry_.berserk_mode ? 8.2f : 6.4f,
                static_cast<uint32_t>(telemetry_.debug_view), sim_dt);

            ren.particles().set_shockwave(active_sw_);
            ren.particles().step_and_render(dev, hdr_tex, depth_tex, vp, cam_right, cam_up, sim_dt);

            const bool invuln = (dash_timer_ > 0.0f || damage_invuln_ > 0.0f);
            const uint32_t b_hits = ren.bullets().step_and_render(
                dev, hdr_tex, depth_tex, vp, cam_right, cam_up,
                player_pos_, 0.65f, invuln, active_sw_,
                24.0f, 155.0f, sim_dt, false);
            telemetry_.bullets_deflected += ren.bullets().last_deflected_count();
            if (b_hits > 0 && !invuln) {
                telemetry_.player_hp = (telemetry_.player_hp > 5u * b_hits) ? (telemetry_.player_hp - 5u * b_hits) : 10u;
                damage_invuln_ = 0.35f;
                chromatic_t_ = 0.45f;
            }
        });

    build_arena_geometry();

    // Player combat mech (chassis + glowing cyan reactor core)
    player_ent_ = spawn_box(player_pos_, {0.95f, 1.0f, 1.15f}, {0.16f, 0.22f, 0.30f}, 0.28f, 0.85f, {0.05f, 0.25f, 0.45f});
    player_core_ent_ = spawn_box(player_pos_ + Vec3{0.0f, 0.55f, 0.0f}, {0.42f, 0.32f, 0.42f},
                                 {0.2f, 0.9f, 1.0f}, 0.15f, 0.2f, {0.4f, 2.6f, 3.2f});

    // Physics floor collider for JoltPhysics integration
    engine_.physics().create_body(physics::BodyDesc{
        EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
        {0.0f, -0.5f, -70.0f}, Quat::identity(), {35.0f, 0.5f, 100.0f}, 0.0f, 0.25f});

    // Spatial ambient reactor audio emitter
    audio_emitter_ = engine_.audio().create_emitter(audio::SoundEmitterDesc{
        {0.0f, 1.5f, -128.0f}, {0.0f, 0.0f, 1.0f}, 2.0f, 120.0f, 0.866f, 0.0f, 0.25f, 0.25f, 0.4f, 110.0f});

    enter_zone(ZoneId::EntryHall);
}

void CoreBreachGame::build_arena_geometry() noexcept {
    // 4-Zone continuous sci-fi data center floor tiles (different roughness/wetness per zone)
    // Zone 1: Brushed metallic lobby
    spawn_box({0.0f, -0.25f, -9.0f}, {28.0f, 0.5f, 32.0f}, {0.22f, 0.26f, 0.32f}, 0.32f, 0.72f);
    // Zone 2: Industrial swarm corridor
    spawn_box({0.0f, -0.25f, -44.0f}, {28.0f, 0.5f, 40.0f}, {0.18f, 0.19f, 0.23f}, 0.38f, 0.65f);
    // Zone 3: Flooded blackout power room (ultra-low roughness 0.06 for crisp wet floor reflections!)
    spawn_box({0.0f, -0.25f, -84.0f}, {30.0f, 0.5f, 40.0f}, {0.09f, 0.12f, 0.16f}, 0.06f, 0.92f);
    // Zone 4: Circular/octagonal Core Brain Boss arena
    spawn_box({0.0f, -0.25f, -128.0f}, {44.0f, 0.5f, 48.0f}, {0.14f, 0.16f, 0.22f}, 0.16f, 0.85f);

    // Side walls & server-rack neon pillars along the entire facility
    for (int i = 0; i < 15; ++i) {
        const float z = 2.0f - float(i) * 10.5f;
        const float wall_x = (z < kZone3MinZ) ? 21.0f : 14.5f;
        const Vec3 strip_emissive = (z > kZone1MinZ) ? Vec3{0.2f, 1.4f, 2.2f}
                                  : (z > kZone2MinZ) ? Vec3{2.4f, 0.2f, 0.15f}
                                  : (z > kZone3MinZ) ? Vec3{0.08f, 0.18f, 0.32f}
                                  : Vec3{1.8f, 0.3f, 2.2f};
        spawn_box({-wall_x, 2.2f, z}, {1.6f, 4.4f, 6.0f}, {0.12f, 0.14f, 0.18f}, 0.4f, 0.75f);
        spawn_box({wall_x, 2.2f, z}, {1.6f, 4.4f, 6.0f}, {0.12f, 0.14f, 0.18f}, 0.4f, 0.75f);
        // Neon wall trim strips
        spawn_box({-wall_x + 0.85f, 1.6f, z}, {0.18f, 0.35f, 4.8f}, {0.9f, 0.9f, 0.9f}, 0.2f, 0.1f, strip_emissive);
        spawn_box({wall_x - 0.85f, 1.6f, z}, {0.18f, 0.35f, 4.8f}, {0.9f, 0.9f, 0.9f}, 0.2f, 0.1f, strip_emissive);
    }

    // Security gates between zones (slide open when zone objective clears)
    gate_ents_[0] = spawn_box({0.0f, 1.6f, kZone1MinZ}, {14.0f, 3.2f, 0.8f}, {0.25f, 0.28f, 0.32f}, 0.3f, 0.8f, {0.1f, 0.8f, 1.2f});
    gate_ents_[1] = spawn_box({0.0f, 1.6f, kZone2MinZ}, {14.0f, 3.2f, 0.8f}, {0.25f, 0.22f, 0.22f}, 0.3f, 0.8f, {1.5f, 0.2f, 0.1f});
    gate_ents_[2] = spawn_box({0.0f, 1.6f, kZone3MinZ}, {14.0f, 3.2f, 0.8f}, {0.22f, 0.20f, 0.30f}, 0.2f, 0.85f, {1.4f, 0.2f, 1.8f});
}

void CoreBreachGame::spawn_zone_entities(ZoneId zone) noexcept {
    const int zi = static_cast<int>(zone);
    if (zone_spawned_[zi]) return;
    zone_spawned_[zi] = true;

    if (zone == ZoneId::EntryHall) {
        // Destructible cover barriers
        const Vec3 barrier_pos[4] = {{-4.5f, 0.85f, -7.0f}, {4.5f, 0.85f, -7.0f}, {-3.0f, 0.85f, -15.0f}, {3.0f, 0.85f, -15.0f}};
        for (const auto& bp : barrier_pos) {
            EntityId be = spawn_box(bp, {3.0f, 1.7f, 0.9f}, {0.35f, 0.38f, 0.42f}, 0.55f, 0.5f, {0.3f, 0.2f, 0.05f});
            barriers_.push_back({be, bp, 35.0f, true});
        }
        // 4 Patrol drones
        for (int i = 0; i < 4; ++i) {
            const Vec3 hp{float(i - 1.5f) * 4.5f, 1.1f, -12.0f - float(i % 2) * 5.0f};
            EntityId de = spawn_box(hp, {1.1f, 0.85f, 1.1f}, {0.2f, 0.22f, 0.28f}, 0.25f, 0.8f, {0.2f, 0.1f, 0.05f});
            EntityId eye = spawn_box(hp + Vec3{0.0f, 0.15f, 0.55f}, {0.42f, 0.24f, 0.24f}, {1.0f, 0.3f, 0.1f}, 0.1f, 0.0f, {3.2f, 0.8f, 0.2f});
            drones_.push_back({de, eye, hp, hp, 55.0f, 0.9f + float(i) * 0.3f, float(i) * 1.5f, false, true, ZoneId::EntryHall});
        }
    } else if (zone == ZoneId::SwarmCorridor) {
        // 600 mechanical swarm bugs (1,200 in Berserk mode!)
        const uint32_t swarm_n = telemetry_.berserk_mode ? 1200u : 600u;
        engine_.renderer().swarm().spawn_wave(engine_.rhi(), swarm_n, {0.0f, 0.35f, -54.0f},
                                              22.0f, 14.0f, 30.0f, {2.8f, 0.35f, 0.15f});
        weapon_ = WeaponType::PiercingLaser;
    } else if (zone == ZoneId::BlackoutPowerRoom) {
        // 5 Elite laser-sweeping drones with intense glowing eyes in the dark flooded room
        for (int i = 0; i < 5; ++i) {
            const Vec3 hp{float(i - 2) * 4.8f, 1.25f, -78.0f - float(i % 2) * 10.0f};
            EntityId de = spawn_box(hp, {1.35f, 1.35f, 1.35f}, {0.10f, 0.11f, 0.14f}, 0.2f, 0.9f, {0.1f, 0.05f, 0.15f});
            EntityId eye = spawn_box(hp + Vec3{0.0f, 0.25f, 0.65f}, {0.55f, 0.22f, 0.22f}, {1.0f, 0.15f, 0.45f}, 0.1f, 0.0f, {4.5f, 0.4f, 1.4f});
            drones_.push_back({de, eye, hp, hp, 85.0f, 0.8f + float(i) * 0.25f, float(i) * 1.1f, true, true, ZoneId::BlackoutPowerRoom});
        }
        // Automatically launch an initial illumination flare on room entry
        throw_flare({0.0f, 0.0f, -1.0f});
    } else if (zone == ZoneId::CoreBrainArena) {
        // Multi-part rotating Core Brain Boss (central reactor + 20 independent counter-rotating geometric armor plates)
        boss_core_ent_ = spawn_box(boss_pos_, {2.6f, 2.6f, 2.6f}, {0.9f, 0.2f, 0.8f}, 0.12f, 0.9f, {3.8f, 0.4f, 2.8f});
        boss_parts_.clear();
        for (int i = 0; i < 20; ++i) {
            const int ring = i / 10;
            const float rad = (ring == 0) ? 3.4f : 5.2f;
            const float spd = (ring == 0) ? 1.35f : -0.95f;
            const float ang = (6.2831853f / 10.0f) * float(i % 10);
            const Vec3 col = (ring == 0) ? Vec3{0.15f, 0.85f, 1.0f} : Vec3{1.0f, 0.25f, 0.55f};
            const Vec3 emi = (ring == 0) ? Vec3{0.4f, 2.4f, 3.0f} : Vec3{2.8f, 0.4f, 1.4f};
            EntityId pe = spawn_box(boss_pos_, {0.95f, 1.45f, 0.55f}, col, 0.18f, 0.85f, emi);
            boss_parts_.push_back({pe, rad, spd, 1.5f + float(ring) * 0.75f, ang, {0.95f, 1.45f, 0.55f}});
        }
        // 4 floor laser grid beams (activated in Phase 2)
        boss_lasers_.clear();
        for (int i = 0; i < 4; ++i) {
            EntityId le = spawn_box({0.0f, -10.0f, boss_pos_.z}, {0.28f, 0.28f, 18.0f},
                                    {1.0f, 0.2f, 0.1f}, 0.1f, 0.0f, {5.0f, 0.6f, 0.2f});
            boss_lasers_.push_back({le, boss_pos_, float(i) * 1.5707963f, 0.55f, 18.0f, false});
        }
    }
}

void CoreBreachGame::enter_zone(ZoneId next_zone) noexcept {
    telemetry_.current_zone = next_zone;
    zone_timer_ = 0.0f;
    spawn_zone_entities(next_zone);

    // Slide open the previous gate
    const int zi = static_cast<int>(next_zone);
    if (zi >= 1 && zi <= 3) {
        if (auto* t = engine_.world().try_get_mut<Transform>(gate_ents_[zi - 1])) {
            t->position.y = -4.0f;
            t->dirty = 1;
        }
    }
}

void CoreBreachGame::toggle_berserk() noexcept {
    telemetry_.berserk_mode = !telemetry_.berserk_mode;
    if (telemetry_.berserk_mode && telemetry_.current_zone != ZoneId::Victory) {
        engine_.renderer().swarm().spawn_wave(engine_.rhi(), 500u,
                                              player_pos_ + Vec3{0.0f, 0.0f, -12.0f},
                                              16.0f, 8.0f, 25.0f, {3.4f, 0.25f, 0.8f});
    }
}

void CoreBreachGame::set_debug_view(render::RenderDebugView view) noexcept {
    telemetry_.debug_view = view;
}

platform::InputSnapshot CoreBreachGame::compute_autoplay_input(float /*dt*/) noexcept {
    platform::InputSnapshot in{};
    in.buttons_mask |= platform::InputSnapshot::kBtnFire;

    // Move smoothly through the 4 zones, aiming at nearest active threat
    float target_z = -12.0f;
    if (telemetry_.current_zone == ZoneId::EntryHall) target_z = -16.0f;
    else if (telemetry_.current_zone == ZoneId::SwarmCorridor) target_z = -46.0f;
    else if (telemetry_.current_zone == ZoneId::BlackoutPowerRoom) target_z = -84.0f;
    else if (telemetry_.current_zone == ZoneId::CoreBrainArena) target_z = -114.0f;
    else target_z = -120.0f;

    const float strafe_x = std::sin(total_time_ * 1.4f) * 6.5f;
    in.move_x = std::clamp((strafe_x - player_pos_.x) * 0.45f, -1.0f, 1.0f);
    in.move_y = std::clamp((player_pos_.z - target_z) * 0.35f, -1.0f, 1.0f);
    if (telemetry_.current_zone == ZoneId::CoreBrainArena && !telemetry_.boss_defeated) {
        const Vec3 to_boss = (boss_pos_ - player_pos_).normalized();
        in.mouse_x = 0.5f + to_boss.x * 0.35f;
        in.mouse_y = 0.5f + to_boss.z * 0.35f;
    } else {
        in.mouse_x = 0.5f + std::sin(total_time_ * 2.1f) * 0.22f;
        in.mouse_y = 0.28f;
    }

    if (shockwave_cooldown_ <= 0.0f && zone_timer_ > 1.2f) {
        in.buttons_mask |= platform::InputSnapshot::kBtnShockwave;
        in.pressed_mask |= platform::InputSnapshot::kBtnShockwave;
    }
    if (dash_cooldown_ <= 0.0f && zone_timer_ > 0.8f) {
        in.buttons_mask |= platform::InputSnapshot::kBtnDash;
        in.pressed_mask |= platform::InputSnapshot::kBtnDash;
    }
    if (telemetry_.current_zone == ZoneId::BlackoutPowerRoom && flare_cooldown_ <= 0.0f) {
        in.buttons_mask |= platform::InputSnapshot::kBtnFlare;
        in.pressed_mask |= platform::InputSnapshot::kBtnFlare;
    }
    return in;
}

void CoreBreachGame::fire_weapon(const Vec3& aim_dir) noexcept {
    const uint32_t mult = telemetry_.berserk_mode ? 5u : 1u;
    if (weapon_ == WeaponType::PlasmaRifle) {
        fire_cooldown_ = 0.095f;
        const Vec3 bp = player_pos_ + aim_dir * 0.9f;
        EntityId be = spawn_box(bp, {0.22f, 0.22f, 0.72f}, {0.2f, 0.95f, 1.0f}, 0.1f, 0.0f, {0.5f, 3.2f, 4.5f});
        bolts_.push_back({be, bp, aim_dir * 34.0f, {0.3f, 1.6f, 2.5f}, 1.6f, 28.0f, false});
        engine_.renderer().particles().emit_burst(bp, 10u * mult, {0.3f, 1.8f, 2.6f}, 2.0f, 7.0f, 0.08f, 0.22f);
    } else if (weapon_ == WeaponType::PiercingLaser) {
        fire_cooldown_ = 0.14f;
        const Vec3 bp = player_pos_ + aim_dir * 1.1f;
        EntityId be = spawn_box(bp, {0.26f, 0.26f, 1.6f}, {1.0f, 0.35f, 0.95f}, 0.1f, 0.0f, {4.5f, 0.6f, 3.8f});
        bolts_.push_back({be, bp, aim_dir * 46.0f, {2.5f, 0.4f, 2.2f}, 1.1f, 42.0f, true});
        // Instant piercing ray through GPU Swarm!
        uint32_t killed = 0;
        kill_pos_scratch_.clear();
        engine_.renderer().swarm().apply_ray_damage(engine_.rhi(), player_pos_, aim_dir, 26.0f, 1.15f, 38.0f, true,
                                                    killed, kill_pos_scratch_);
        if (killed > 0) {
            telemetry_.kills += killed;
            telemetry_.score += killed * 25u;
            for (const auto& kp : kill_pos_scratch_) {
                engine_.renderer().particles().emit_burst(kp, 48u * mult, {2.8f, 0.95f, 0.25f}, 4.0f, 14.0f, 0.13f, 0.85f);
            }
        }
    } else {
        // ScatterShotgun: 5-pellet cone
        fire_cooldown_ = 0.28f;
        const float base_a = std::atan2(aim_dir.z, aim_dir.x);
        for (int i = -2; i <= 2; ++i) {
            const float a = base_a + float(i) * 0.13f;
            const Vec3 d{std::cos(a), 0.0f, std::sin(a)};
            const Vec3 bp = player_pos_ + d * 0.9f;
            EntityId be = spawn_box(bp, {0.2f, 0.2f, 0.55f}, {1.0f, 0.8f, 0.2f}, 0.1f, 0.0f, {4.2f, 2.2f, 0.4f});
            bolts_.push_back({be, bp, d * 30.0f, {2.6f, 1.4f, 0.3f}, 0.9f, 22.0f, false});
        }
        engine_.renderer().particles().emit_burst(player_pos_ + aim_dir * 0.8f, 24u * mult,
                                                  {2.6f, 1.5f, 0.4f}, 3.0f, 11.0f, 0.1f, 0.35f);
    }
}

void CoreBreachGame::trigger_shockwave() noexcept {
    shockwave_cooldown_ = 2.4f;
    shockwave_visual_t_ = 0.55f;
    active_sw_ = {player_pos_, 13.5f, 22.0f};
    ++telemetry_.shockwaves_fired;

    const uint32_t mult = telemetry_.berserk_mode ? 5u : 1u;
    engine_.renderer().particles().emit_burst(player_pos_, 320u * mult, {0.3f, 1.9f, 3.2f}, 6.0f, 20.0f, 0.16f, 0.9f);

    uint32_t killed = 0;
    kill_pos_scratch_.clear();
    engine_.renderer().swarm().apply_radial_damage(engine_.rhi(), player_pos_, 13.5f, 45.0f, 18.0f, killed, kill_pos_scratch_);
    if (killed > 0) {
        telemetry_.kills += killed;
        telemetry_.score += killed * 30u;
        for (const auto& kp : kill_pos_scratch_) {
            engine_.renderer().particles().emit_burst(kp, 64u * mult, {3.0f, 1.1f, 0.25f}, 4.5f, 16.0f, 0.14f, 0.95f);
        }
    }
}

void CoreBreachGame::throw_flare(const Vec3& aim_dir) noexcept {
    flare_cooldown_ = 1.6f;
    ++telemetry_.flares_thrown;
    const Vec3 fp = player_pos_ + Vec3{0.0f, 0.4f, 0.0f};
    EntityId fe = spawn_box(fp, {0.26f, 0.26f, 0.26f}, {1.0f, 0.95f, 0.7f}, 0.1f, 0.0f, {4.8f, 4.2f, 1.8f});
    flares_.push_back({fe, fp, aim_dir * 13.0f + Vec3{0.0f, 4.5f, 0.0f}, 9.5f});
}

void CoreBreachGame::update_player(float dt, const platform::InputSnapshot& in) noexcept {
    if (in.viz_mode_key >= 0 && in.viz_mode_key <= 5) {
        telemetry_.debug_view = static_cast<render::RenderDebugView>(in.viz_mode_key);
    }
    if (in.pressed_mask & platform::InputSnapshot::kBtnToggleHud) {
        inspector_open_ = !inspector_open_;
    }
    if (in.pressed_mask & platform::InputSnapshot::kBtnBerserk) {
        toggle_berserk();
    }
    if (in.pressed_mask & platform::InputSnapshot::kBtnWeaponSwitch) {
        weapon_ = static_cast<WeaponType>((static_cast<uint8_t>(weapon_) + 1u) % 3u);
    }

    // Aim direction from normalized mouse screen position around center (0.5, 0.5)
    Vec3 aim{in.mouse_x - 0.5f, 0.0f, in.mouse_y - 0.5f};
    if (aim.length_sq() > 1e-5f) {
        player_aim_ = aim.normalized();
    }

    fire_cooldown_ = std::max(0.0f, fire_cooldown_ - dt);
    dash_cooldown_ = std::max(0.0f, dash_cooldown_ - dt);
    shockwave_cooldown_ = std::max(0.0f, shockwave_cooldown_ - dt);
    flare_cooldown_ = std::max(0.0f, flare_cooldown_ - dt);
    damage_invuln_ = std::max(0.0f, damage_invuln_ - dt);

    // Space: Dash with invulnerability frames + neon afterimages
    if ((in.pressed_mask & platform::InputSnapshot::kBtnDash) && dash_cooldown_ <= 0.0f) {
        dash_timer_ = 0.22f;
        dash_cooldown_ = 0.95f;
        Vec3 mv{in.move_x, 0.0f, -in.move_y};
        dash_dir_ = (mv.length_sq() > 0.01f) ? mv.normalized() : player_aim_;
        ++telemetry_.dashes_used;
    }

    Vec3 velocity{0.0f, 0.0f, 0.0f};
    if (dash_timer_ > 0.0f) {
        dash_timer_ -= dt;
        velocity = dash_dir_ * 26.0f;
        // Spawn glowing cyan afterimage trail
        EntityId ae = spawn_box(player_pos_, {0.85f, 0.9f, 1.0f}, {0.15f, 0.8f, 1.0f}, 0.2f, 0.3f, {0.4f, 2.2f, 3.0f});
        afterimages_.push_back({ae, 0.24f});
    } else {
        Vec3 mv{in.move_x, 0.0f, -in.move_y};
        if (mv.length_sq() > 1.0f) mv = mv.normalized();
        velocity = mv * 11.5f;
    }

    const float half_w = (telemetry_.current_zone == ZoneId::CoreBrainArena) ? 19.0f : 12.5f;
    const float max_z = kZone1MaxZ - 1.5f;
    const float min_z = (telemetry_.current_zone == ZoneId::EntryHall) ? (kZone1MinZ + 1.2f)
                      : (telemetry_.current_zone == ZoneId::SwarmCorridor) ? (kZone2MinZ + 1.2f)
                      : (telemetry_.current_zone == ZoneId::BlackoutPowerRoom) ? (kZone3MinZ + 1.2f)
                      : (kZone4MinZ + 2.0f);
    player_pos_.x = std::clamp(player_pos_.x + velocity.x * dt, -half_w, half_w);
    player_pos_.z = std::clamp(player_pos_.z + velocity.z * dt, min_z, max_z);

    // Update player & core transforms
    const float yaw = std::atan2(player_aim_.x, player_aim_.z);
    const Quat rot = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
    if (auto* t = engine_.world().try_get_mut<Transform>(player_ent_)) {
        t->position = player_pos_;
        t->rotation = rot;
        t->dirty = 1;
    }
    if (auto* ct = engine_.world().try_get_mut<Transform>(player_core_ent_)) {
        ct->position = player_pos_ + Vec3{0.0f, 0.58f, 0.0f};
        ct->rotation = rot;
        ct->dirty = 1;
    }

    // Actions: LMB fire, RMB shockwave, F/Q flare
    if ((in.buttons_mask & platform::InputSnapshot::kBtnFire) && fire_cooldown_ <= 0.0f) {
        fire_weapon(player_aim_);
    }
    if ((in.pressed_mask & platform::InputSnapshot::kBtnShockwave) && shockwave_cooldown_ <= 0.0f) {
        trigger_shockwave();
    }
    if ((in.pressed_mask & platform::InputSnapshot::kBtnFlare) && flare_cooldown_ <= 0.0f) {
        throw_flare(player_aim_);
    }

    // Fade dash afterimages
    for (size_t i = 0; i < afterimages_.size();) {
        afterimages_[i].life -= dt;
        if (afterimages_[i].life <= 0.0f) {
            engine_.world().destroy(afterimages_[i].entity);
            afterimages_.erase(afterimages_.begin() + static_cast<ptrdiff_t>(i));
        } else {
            if (auto* t = engine_.world().try_get_mut<Transform>(afterimages_[i].entity)) {
                const float s = afterimages_[i].life / 0.24f;
                t->scale = {0.85f * s, 0.9f * s, 1.0f * s};
                t->dirty = 1;
            }
            ++i;
        }
    }

    // Swarm contact damage check
    if (dash_timer_ <= 0.0f && damage_invuln_ <= 0.0f) {
        if (engine_.renderer().swarm().check_player_contact(player_pos_, 0.95f) > 0) {
            telemetry_.player_hp = (telemetry_.player_hp > 6u) ? (telemetry_.player_hp - 6u) : 15u;
            damage_invuln_ = 0.45f;
            chromatic_t_ = 0.4f;
        }
    }
}

void CoreBreachGame::update_projectiles_and_flares(float dt) noexcept {
    const uint32_t mult = telemetry_.berserk_mode ? 5u : 1u;

    for (size_t i = 0; i < bolts_.size();) {
        auto& b = bolts_[i];
        b.pos = b.pos + b.vel * dt;
        b.life -= dt;
        bool hit = false;

        // Hit destructible barriers (Zone 1)
        for (auto& bar : barriers_) {
            if (!bar.alive) continue;
            if (std::abs(b.pos.x - bar.pos.x) < 1.7f && std::abs(b.pos.z - bar.pos.z) < 0.9f) {
                bar.hp -= b.damage;
                hit = !b.piercing;
                engine_.renderer().particles().emit_burst(b.pos, 32u * mult, {2.5f, 1.4f, 0.35f}, 3.0f, 10.0f, 0.12f, 0.65f);
                if (bar.hp <= 0.0f) {
                    bar.alive = false;
                    engine_.world().destroy(bar.entity);
                    telemetry_.score += 100u;
                    engine_.renderer().particles().emit_burst(bar.pos, 180u * mult, {2.8f, 1.3f, 0.3f}, 4.0f, 15.0f, 0.16f, 1.0f);
                }
                break;
            }
        }

        // Hit Patrol & Elite Drones
        if (!hit) {
            for (auto& d : drones_) {
                if (!d.alive) continue;
                if (dist2_xz(b.pos, d.pos) < 1.45f * 1.45f) {
                    d.hp -= b.damage;
                    hit = !b.piercing;
                    engine_.renderer().particles().emit_burst(b.pos, 40u * mult, {3.0f, 0.6f, 0.2f}, 3.5f, 11.0f, 0.12f, 0.6f);
                    if (d.hp <= 0.0f) {
                        d.alive = false;
                        engine_.world().destroy(d.entity);
                        engine_.world().destroy(d.eye_entity);
                        ++telemetry_.kills;
                        telemetry_.score += d.is_elite ? 300u : 150u;
                        engine_.renderer().particles().emit_burst(d.pos, 260u * mult, {3.2f, 0.8f, 0.25f}, 5.0f, 17.0f, 0.16f, 1.05f);
                    }
                    break;
                }
            }
        }

        // Hit Core Brain Boss (Zone 4)
        if (!hit && telemetry_.current_zone == ZoneId::CoreBrainArena && !telemetry_.boss_defeated) {
            if (dist2_xz(b.pos, boss_pos_) < 3.6f * 3.6f) {
                telemetry_.boss_hp = std::max(0.0f, telemetry_.boss_hp - b.damage);
                hit = !b.piercing;
                engine_.renderer().particles().emit_burst(b.pos, 48u * mult, {3.0f, 0.5f, 2.8f}, 4.0f, 13.0f, 0.14f, 0.75f);
                if (telemetry_.boss_hp <= 0.0f) {
                    telemetry_.boss_defeated = true;
                    telemetry_.score += 5000u;
                    victory_slowmo_t_ = 2.6f;
                    shockwave_visual_t_ = 1.1f;
                    chromatic_t_ = 0.85f;
                    active_sw_ = {boss_pos_, 28.0f, 32.0f};
                    engine_.set_time_scale(0.22f);
                    engine_.renderer().bullets().clear(engine_.rhi());
                    // Ultimate 20,000+ GPU particle core explosion!
                    engine_.renderer().particles().emit_burst(boss_pos_, 8192u, {3.5f, 0.8f, 2.8f}, 6.0f, 26.0f, 0.22f, 1.8f);
                    engine_.renderer().particles().emit_burst(boss_pos_, 8192u, {0.4f, 2.8f, 3.6f}, 4.0f, 22.0f, 0.18f, 1.6f);
                    engine_.renderer().particles().emit_burst(boss_pos_, 4096u, {3.8f, 2.2f, 0.5f}, 8.0f, 30.0f, 0.20f, 1.9f);
                    engine_.world().destroy(boss_core_ent_);
                    for (auto& bp : boss_parts_) engine_.world().destroy(bp.entity);
                    boss_parts_.clear();
                    for (auto& lb : boss_lasers_) engine_.world().destroy(lb.entity);
                    boss_lasers_.clear();
                    enter_zone(ZoneId::Victory);
                }
            }
        }

        if (hit || b.life <= 0.0f) {
            engine_.world().destroy(b.entity);
            bolts_.erase(bolts_.begin() + static_cast<ptrdiff_t>(i));
        } else {
            if (auto* t = engine_.world().try_get_mut<Transform>(b.entity)) {
                t->position = b.pos;
                t->dirty = 1;
            }
            ++i;
        }
    }

    // Update illumination flares (bounce on wet floor & glow intensely)
    for (size_t i = 0; i < flares_.size();) {
        auto& fl = flares_[i];
        fl.life -= dt;
        fl.vel.y -= 14.0f * dt;
        fl.pos = fl.pos + fl.vel * dt;
        if (fl.pos.y < 0.22f) {
            fl.pos.y = 0.22f;
            fl.vel.y = std::abs(fl.vel.y) * 0.45f;
            fl.vel.x *= 0.72f;
            fl.vel.z *= 0.72f;
        }
        if (fl.life <= 0.0f) {
            engine_.world().destroy(fl.entity);
            flares_.erase(flares_.begin() + static_cast<ptrdiff_t>(i));
        } else {
            if (auto* t = engine_.world().try_get_mut<Transform>(fl.entity)) {
                t->position = fl.pos;
                t->dirty = 1;
            }
            ++i;
        }
    }
}

void CoreBreachGame::update_drones_and_boss(float dt) noexcept {
    // Update drones
    uint32_t alive_z1 = 0;
    uint32_t alive_z3 = 0;
    for (auto& d : drones_) {
        if (!d.alive) continue;
        if (d.zone == ZoneId::EntryHall) ++alive_z1;
        if (d.zone == ZoneId::BlackoutPowerRoom) ++alive_z3;

        d.phase += dt * (d.is_elite ? 1.8f : 1.3f);
        d.pos.x = d.home.x + std::sin(d.phase) * 2.6f;
        d.pos.z = d.home.z + std::cos(d.phase * 0.7f) * 1.4f;
        if (auto* t = engine_.world().try_get_mut<Transform>(d.entity)) {
            t->position = d.pos;
            t->rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, d.phase);
            t->dirty = 1;
        }
        if (auto* et = engine_.world().try_get_mut<Transform>(d.eye_entity)) {
            et->position = d.pos + Vec3{0.0f, 0.2f, 0.65f};
            et->dirty = 1;
        }
        if (d.zone == telemetry_.current_zone) {
            d.fire_cd -= dt;
            if (d.fire_cd <= 0.0f) {
                d.fire_cd = d.is_elite ? 1.15f : 1.7f;
                const Vec3 to_p = (player_pos_ - d.pos).normalized();
                engine_.renderer().bullets().emit_bullet(
                    d.pos + Vec3{0.0f, -0.3f, 0.0f}, to_p * (d.is_elite ? 13.5f : 10.0f),
                    d.is_elite ? Vec3{3.5f, 0.3f, 1.4f} : Vec3{2.8f, 0.9f, 0.2f}, 0.0f, 0.26f, 3.8f);
            }
        }
    }

    // Zone 4: Core Brain Boss AI (Phase 1 spiral GPU bullet-hell + Phase 2 swarm & rotating laser grid)
    if (telemetry_.current_zone == ZoneId::CoreBrainArena && !telemetry_.boss_defeated) {
        boss_spiral_angle_ += dt * 1.65f;
        if (auto* ct = engine_.world().try_get_mut<Transform>(boss_core_ent_)) {
            ct->position = boss_pos_ + Vec3{0.0f, 0.35f * std::sin(total_time_ * 2.5f), 0.0f};
            ct->rotation = Quat::from_axis_angle({0.4f, 1.0f, 0.2f}, total_time_ * 1.4f);
            ct->dirty = 1;
        }
        for (const auto& bp : boss_parts_) {
            const float a = bp.angle_offset + total_time_ * bp.orbit_speed;
            if (auto* t = engine_.world().try_get_mut<Transform>(bp.entity)) {
                t->position = boss_pos_ + Vec3{std::cos(a) * bp.orbit_radius,
                                               bp.height - 1.5f + 0.3f * std::sin(a * 2.0f),
                                               std::sin(a) * bp.orbit_radius};
                t->rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, -a);
                t->dirty = 1;
            }
        }

        // Phase 2 transition at 50% HP
        if (!boss_phase2_triggered_ && telemetry_.boss_hp <= 500.0f) {
            boss_phase2_triggered_ = true;
            chromatic_t_ = 0.55f;
            const uint32_t add_swarm = telemetry_.berserk_mode ? 600u : 280u;
            engine_.renderer().swarm().spawn_wave(engine_.rhi(), add_swarm,
                                                  boss_pos_ + Vec3{0.0f, 0.0f, 10.0f},
                                                  24.0f, 8.0f, 25.0f, {2.4f, 0.2f, 3.2f});
            for (auto& lb : boss_lasers_) lb.active = true;
        }

        // Emit colorful geometric GPU spiral bullet-hell
        boss_fire_timer_ -= dt;
        if (boss_fire_timer_ <= 0.0f) {
            boss_fire_timer_ = boss_phase2_triggered_ ? 0.16f : 0.22f;
            const uint32_t petals = telemetry_.berserk_mode ? 36u : 20u;
            const Vec3 col = boss_phase2_triggered_ ? Vec3{2.8f, 0.35f, 3.4f} : Vec3{0.4f, 2.4f, 3.2f};
            engine_.renderer().bullets().emit_spiral_ring(boss_pos_, petals, boss_spiral_angle_, 10.5f, col, true, 0.25f);
        }

        // Rotate Phase 2 floor laser grid
        for (auto& lb : boss_lasers_) {
            if (!lb.active) continue;
            lb.angle += lb.angular_vel * dt;
            if (auto* t = engine_.world().try_get_mut<Transform>(lb.entity)) {
                t->position = boss_pos_ + Vec3{std::cos(lb.angle) * (lb.length * 0.5f), 0.35f - boss_pos_.y,
                                               std::sin(lb.angle) * (lb.length * 0.5f)};
                t->rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, -lb.angle + 1.5707963f);
                t->dirty = 1;
            }
        }
    }

    // Zone progression triggers
    if (telemetry_.current_zone == ZoneId::EntryHall && (alive_z1 == 0 || (autoplay_ && zone_timer_ > 1.8f))) {
        enter_zone(ZoneId::SwarmCorridor);
    } else if (telemetry_.current_zone == ZoneId::SwarmCorridor &&
               (engine_.renderer().swarm().alive_count() <= 15u || (autoplay_ && zone_timer_ > 2.2f))) {
        enter_zone(ZoneId::BlackoutPowerRoom);
    } else if (telemetry_.current_zone == ZoneId::BlackoutPowerRoom &&
               (alive_z3 == 0 || (autoplay_ && zone_timer_ > 2.2f))) {
        enter_zone(ZoneId::CoreBrainArena);
    }
}

void CoreBreachGame::update_lighting_and_fx(float dt) noexcept {
    // Smooth slow-motion recovery after Boss explosion
    if (victory_slowmo_t_ > 0.0f) {
        victory_slowmo_t_ = std::max(0.0f, victory_slowmo_t_ - dt);
        if (victory_slowmo_t_ <= 0.0f) engine_.set_time_scale(1.0f);
    }

    if (shockwave_visual_t_ > 0.0f) {
        shockwave_visual_t_ = std::max(0.0f, shockwave_visual_t_ - dt);
    }
    if (chromatic_t_ > 0.0f) {
        chromatic_t_ = std::max(0.0f, chromatic_t_ - dt);
    }

    render::SceneFxState fx{};
    fx.time_sec = total_time_;
    fx.debug_view = telemetry_.debug_view;
    fx.chromatic_aberration = (chromatic_t_ > 0.0f) ? (chromatic_t_ * 2.2f) : 0.0f;
    if (shockwave_visual_t_ > 0.0f) {
        const float p = 1.0f - (shockwave_visual_t_ / 0.55f);
        fx.shockwave_radius = std::clamp(p * 0.65f, 0.02f, 0.85f);
        fx.shockwave_strength = (1.0f - std::clamp(p, 0.0f, 1.0f)) * 1.4f;
        fx.shockwave_uv[0] = 0.5f;
        fx.shockwave_uv[1] = 0.5f;
    }

    if (telemetry_.current_zone == ZoneId::EntryHall) {
        fx.dir_light_dir = {0.45f, 0.85f, 0.35f};
        fx.dir_light_color = {0.92f, 0.96f, 1.0f};
        fx.dir_light_intensity = 3.2f;
        fx.ibl_strength = 0.72f;
        fx.ssr_strength = 0.35f;
        fx.bloom_intensity = 0.55f;
        fx.exposure = 1.15f;
    } else if (telemetry_.current_zone == ZoneId::SwarmCorridor) {
        fx.dir_light_dir = {0.3f, 0.8f, 0.4f};
        fx.dir_light_color = {1.0f, 0.65f, 0.55f};
        fx.dir_light_intensity = 1.4f;
        fx.ibl_strength = 0.35f;
        fx.ssr_strength = 0.50f;
        fx.bloom_intensity = 0.80f;
        fx.exposure = 1.20f;
    } else if (telemetry_.current_zone == ZoneId::BlackoutPowerRoom) {
        // Pitch black blackout power room — illuminated purely by dynamic point lights & SSR!
        fx.dir_light_dir = {0.2f, 0.9f, 0.2f};
        fx.dir_light_color = {0.4f, 0.5f, 0.8f};
        fx.dir_light_intensity = 0.04f;
        fx.ibl_strength = 0.04f;
        fx.ssr_strength = 0.95f;
        fx.bloom_intensity = 1.05f;
        fx.exposure = 1.35f;
        fx.clear_rgba[0] = 0.005f; fx.clear_rgba[1] = 0.008f; fx.clear_rgba[2] = 0.015f;
    } else {
        fx.dir_light_dir = {0.35f, 0.85f, 0.35f};
        fx.dir_light_color = {0.75f, 0.65f, 1.0f};
        fx.dir_light_intensity = 1.2f;
        fx.ibl_strength = 0.38f;
        fx.ssr_strength = 0.72f;
        fx.bloom_intensity = 0.95f;
        fx.exposure = 1.25f;
    }
    engine_.renderer().set_scene_fx(fx);

    // Populate real Clustered Forward+ dynamic point lights (player, bolts, flares, alarms, drones, boss)
    engine_.clear_point_lights();
    engine_.submit_point_light({player_pos_ + Vec3{0.0f, 1.4f, 0.0f}, 11.0f, {0.25f, 0.85f, 1.0f}, 4.5f});

    for (const auto& b : bolts_) {
        engine_.submit_point_light({b.pos, 7.5f, b.color, 3.2f});
    }
    for (const auto& fl : flares_) {
        const float pulse = 0.85f + 0.15f * std::sin(total_time_ * 14.0f);
        engine_.submit_point_light({fl.pos + Vec3{0.0f, 0.6f, 0.0f}, 19.0f, {1.0f, 0.92f, 0.65f}, 7.5f * pulse});
    }
    for (const auto& d : drones_) {
        if (!d.alive) continue;
        engine_.submit_point_light({d.pos + Vec3{0.0f, 0.4f, 0.0f}, 8.5f,
                                    d.is_elite ? Vec3{1.0f, 0.15f, 0.55f} : Vec3{1.0f, 0.45f, 0.15f}, 3.5f});
    }
    // Zone 2 rotating red alarm lights along corridor walls
    if (telemetry_.current_zone == ZoneId::SwarmCorridor) {
        for (int i = 0; i < 6; ++i) {
            const float z = -28.0f - float(i) * 6.0f;
            const float sweep = std::sin(total_time_ * 5.0f + float(i) * 1.1f);
            const float side = (i & 1) ? 12.0f : -12.0f;
            engine_.submit_point_light({{side + sweep * 2.0f, 3.2f, z}, 14.0f, {1.0f, 0.08f, 0.05f}, 5.5f});
        }
    }
    // Zone 4 Core Brain Boss pulsing reactor + orbit lights
    if (telemetry_.current_zone == ZoneId::CoreBrainArena && !telemetry_.boss_defeated) {
        engine_.submit_point_light({boss_pos_, 26.0f, {0.95f, 0.25f, 1.0f}, 8.5f});
        for (int i = 0; i < 4; ++i) {
            const float a = total_time_ * 1.8f + float(i) * 1.5707963f;
            engine_.submit_point_light({boss_pos_ + Vec3{std::cos(a) * 6.5f, 1.2f, std::sin(a) * 6.5f},
                                        12.0f, {0.2f, 0.9f, 1.0f}, 4.0f});
        }
    }

    // Update top-down angled follow camera
    render::CameraState cam = engine_.camera();
    cam.position = player_pos_ + Vec3{0.0f, 19.5f, 12.5f};
    cam.target = player_pos_ + Vec3{0.0f, 0.0f, -2.5f};
    engine_.set_camera(cam);
}

void CoreBreachGame::render_hud(uint32_t width, uint32_t height) noexcept {
    auto& ren = engine_.renderer();
    const float fw = static_cast<float>(width > 0 ? width : 1280);
    (void)height;

    // Top-left Gameplay HUD (Zone, HP, Weapon, Score, Boss HP)
    ren.queue_ui_rect(14.0f, 14.0f, 290.0f, 94.0f, 0.04f, 0.07f, 0.12f, 0.78f);
    char line[96];
    std::snprintf(line, sizeof(line), "CORE BREACH | %s", zone_name(telemetry_.current_zone));
    ren.queue_ui_text(22.0f, 22.0f, 1.0f, line, 0.25f, 0.95f, 1.0f, 1.0f);
    std::snprintf(line, sizeof(line), "HP:%u  WPN:%s  SCORE:%u",
                  telemetry_.player_hp, weapon_name(weapon_), telemetry_.score);
    ren.queue_ui_text(22.0f, 40.0f, 1.0f, line, 0.92f, 0.96f, 1.0f, 1.0f);
    std::snprintf(line, sizeof(line), "KILLS:%u  [E]WPN [SPC]DASH [RMB]WAVE", telemetry_.kills);
    ren.queue_ui_text(22.0f, 58.0f, 0.9f, line, 0.70f, 0.82f, 0.92f, 1.0f);

    if (telemetry_.current_zone == ZoneId::CoreBrainArena && !telemetry_.boss_defeated) {
        const float ratio = std::clamp(telemetry_.boss_hp / 1000.0f, 0.0f, 1.0f);
        ren.queue_ui_rect(22.0f, 78.0f, 260.0f, 12.0f, 0.18f, 0.06f, 0.12f, 0.9f);
        ren.queue_ui_rect(22.0f, 78.0f, 260.0f * ratio, 12.0f, 1.0f, 0.2f, 0.7f, 1.0f);
    } else if (telemetry_.current_zone == ZoneId::Victory) {
        std::snprintf(line, sizeof(line), "VICTORY! GRADE: S  SCORE:%u", telemetry_.score);
        ren.queue_ui_text(22.0f, 78.0f, 1.05f, line, 0.3f, 1.0f, 0.55f, 1.0f);
    }

    // Top-right Collapsible Engine Inspector HUD (Tab / F1 to toggle)
    if (inspector_open_) {
        const float px = std::max(320.0f, fw - 318.0f);
        ren.queue_ui_rect(px, 14.0f, 304.0f, 184.0f, 0.03f, 0.05f, 0.09f, 0.84f);
        ren.queue_ui_text(px + 10.0f, 22.0f, 1.0f, "ENGINE INSPECTOR [TAB]", 0.3f, 1.0f, 0.85f, 1.0f);

        std::snprintf(line, sizeof(line), "FPS:%4.0f  CPU:%4.1fms", telemetry_.last_fps, telemetry_.last_cpu_ms);
        ren.queue_ui_text(px + 10.0f, 40.0f, 0.95f, line, 0.92f, 0.95f, 1.0f, 1.0f);

        std::snprintf(line, sizeof(line), "COMPUTE:%4.2fms  RENDER:%4.2fms",
                      telemetry_.last_compute_ms, telemetry_.last_render_ms);
        ren.queue_ui_text(px + 10.0f, 58.0f, 0.95f, line, 0.92f, 0.95f, 1.0f, 1.0f);

        std::snprintf(line, sizeof(line), "DRAWS:%llu  LIGHTS:%u",
                      static_cast<unsigned long long>(telemetry_.last_draw_calls),
                      ren.last_stats().active_lights);
        ren.queue_ui_text(px + 10.0f, 76.0f, 0.95f, line, 0.85f, 0.92f, 1.0f, 1.0f);

        std::snprintf(line, sizeof(line), "PARTICLES:%u  SWARM:%u",
                      ren.particles().active_estimate(), ren.swarm().alive_count());
        ren.queue_ui_text(px + 10.0f, 94.0f, 0.95f, line, 1.0f, 0.82f, 0.35f, 1.0f);

        std::snprintf(line, sizeof(line), "BULLETS:%u  DEFLECT:%u",
                      ren.bullets().active_count(), telemetry_.bullets_deflected);
        ren.queue_ui_text(px + 10.0f, 112.0f, 0.95f, line, 1.0f, 0.45f, 0.85f, 1.0f);

        std::snprintf(line, sizeof(line), "PASS[1-6]: %s", render::debug_view_name(telemetry_.debug_view));
        ren.queue_ui_text(px + 10.0f, 134.0f, 0.95f, line, 0.35f, 0.95f, 1.0f, 1.0f);

        std::snprintf(line, sizeof(line), "BERSERK[B]: %s (5xFX/2xAI)", telemetry_.berserk_mode ? "ON" : "OFF");
        ren.queue_ui_text(px + 10.0f, 154.0f, 0.95f, line,
                          telemetry_.berserk_mode ? 1.0f : 0.65f,
                          telemetry_.berserk_mode ? 0.25f : 0.75f,
                          telemetry_.berserk_mode ? 0.35f : 0.85f, 1.0f);
    }
}

void CoreBreachGame::update_and_render(float dt_seconds, const platform::InputSnapshot& host_input) noexcept {
    const auto cpu_t0 = std::chrono::steady_clock::now();
    const float dt = std::clamp(dt_seconds, 0.001f, 0.05f);
    last_dt_ = dt;
    total_time_ += dt;
    zone_timer_ += dt;

    // Clear one-frame shockwave physics impulse before player input may trigger a new one
    active_sw_.radius = 0.0f;
    active_sw_.strength = 0.0f;

    const platform::InputSnapshot in = autoplay_ ? compute_autoplay_input(dt) : host_input;
    update_player(dt, in);
    update_projectiles_and_flares(dt);
    update_drones_and_boss(dt);
    update_lighting_and_fx(dt);

    const auto& rhi_stats = engine_.rhi().stats();
    const auto& ren_stats = engine_.renderer().last_stats();
    render_hud(ren_stats.output_width > 0 ? ren_stats.output_width : 1280u,
               ren_stats.output_height > 0 ? ren_stats.output_height : 720u);

    (void)engine_.tick(static_cast<double>(dt));

    telemetry_.last_cpu_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - cpu_t0).count();
    telemetry_.last_fps = (dt > 0.0001f) ? (1.0 / static_cast<double>(dt)) : 60.0;
    telemetry_.last_compute_ms = rhi_stats.compute_pass_ms;
    telemetry_.last_render_ms = rhi_stats.render_pass_ms;
    telemetry_.last_draw_calls = rhi_stats.draw_calls_this_frame;

    telemetry_.peak_particles = std::max(telemetry_.peak_particles, engine_.renderer().particles().active_estimate());
    telemetry_.peak_swarm = std::max(telemetry_.peak_swarm, engine_.renderer().swarm().alive_count());
    telemetry_.peak_bullets = std::max(telemetry_.peak_bullets, engine_.renderer().bullets().active_count());
    telemetry_.peak_lights = std::max(telemetry_.peak_lights, engine_.renderer().last_stats().active_lights);
}

} // namespace moonlite::core_breach
