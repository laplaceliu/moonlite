#pragma once

#include "moonlite/runtime/engine.hpp"

#include <cstdint>
#include <vector>

namespace moonlite::core_breach {

enum class ZoneId : uint8_t {
    EntryHall = 0,         // Zone 1: PBR, shadows, destructible cover, patrol drones
    SwarmCorridor = 1,     // Zone 2: 500-2000 GPU Boids swarm + alarm lights + spark explosions
    BlackoutPowerRoom = 2, // Zone 3: Pitch black + wet floor SSR + dynamic lights + flares + elite lasers
    CoreBrainArena = 3,    // Zone 4: Multi-part rotating Core Brain Boss + GPU bullet-hell + laser grid
    Victory = 4,           // Cleared + slow-motion explosion + performance rating
};

enum class WeaponType : uint8_t {
    PlasmaRifle = 0,
    PiercingLaser = 1,
    ScatterShotgun = 2,
};

struct CoreBreachTelemetry {
    ZoneId current_zone{ZoneId::EntryHall};
    uint32_t score{0};
    uint32_t kills{0};
    uint32_t peak_particles{0};
    uint32_t peak_swarm{0};
    uint32_t peak_bullets{0};
    uint32_t peak_lights{0};
    uint32_t shockwaves_fired{0};
    uint32_t dashes_used{0};
    uint32_t flares_thrown{0};
    uint32_t bullets_deflected{0};
    uint32_t player_hp{100};
    float boss_hp{1000.0f};
    bool boss_defeated{false};
    bool berserk_mode{false};
    render::RenderDebugView debug_view{render::RenderDebugView::Final};
    double last_fps{60.0};
    double last_cpu_ms{0.0};
    double last_compute_ms{0.0};
    double last_render_ms{0.0};
    uint64_t last_draw_calls{0};
};

// Complete 4-zone Top-Down Twin-Stick WebGPU Tech Showcase ("Core Breach")
class CoreBreachGame {
public:
    explicit CoreBreachGame(MoonLiteEngine& engine) noexcept : engine_(engine) {}

    void initialize() noexcept;
    void set_autoplay(bool enabled) noexcept { autoplay_ = enabled; }
    void toggle_berserk() noexcept;
    void set_debug_view(render::RenderDebugView view) noexcept;
    void set_inspector_visible(bool visible) noexcept { inspector_open_ = visible; }

    // Advance one frame of game simulation + submit lights/FX/UI + tick MoonLiteEngine
    void update_and_render(float dt_seconds, const platform::InputSnapshot& host_input) noexcept;

    const CoreBreachTelemetry& telemetry() const noexcept { return telemetry_; }

private:
    struct DestructibleBarrier {
        EntityId entity{EntityId::null()};
        Vec3 pos{};
        float hp{40.0f};
        bool alive{true};
    };

    struct PatrolDrone {
        EntityId entity{EntityId::null()};
        EntityId eye_entity{EntityId::null()};
        Vec3 home{};
        Vec3 pos{};
        float hp{60.0f};
        float fire_cd{1.0f};
        float phase{0.0f};
        bool is_elite{false};
        bool alive{true};
        ZoneId zone{ZoneId::EntryHall};
    };

    struct PlayerBolt {
        EntityId entity{EntityId::null()};
        Vec3 pos{};
        Vec3 vel{};
        Vec3 color{};
        float life{0.0f};
        float damage{25.0f};
        bool piercing{false};
    };

    struct Flare {
        EntityId entity{EntityId::null()};
        Vec3 pos{};
        Vec3 vel{};
        float life{0.0f};
    };

    struct DashAfterimage {
        EntityId entity{EntityId::null()};
        float life{0.0f};
    };

    struct BossPart {
        EntityId entity{EntityId::null()};
        float orbit_radius{2.0f};
        float orbit_speed{1.2f};
        float height{1.6f};
        float angle_offset{0.0f};
        Vec3 scale{0.8f, 0.8f, 0.8f};
    };

    struct LaserBeam {
        EntityId entity{EntityId::null()};
        Vec3 origin{};
        float angle{0.0f};
        float angular_vel{0.6f};
        float length{18.0f};
        bool active{false};
    };

    EntityId spawn_box(const Vec3& pos, const Vec3& scale, const Vec3& color,
                       float roughness, float metallic, const Vec3& emissive = {0, 0, 0}) noexcept;
    void build_arena_geometry() noexcept;
    void spawn_zone_entities(ZoneId zone) noexcept;
    void enter_zone(ZoneId next_zone) noexcept;

    platform::InputSnapshot compute_autoplay_input(float dt) noexcept;
    void update_player(float dt, const platform::InputSnapshot& in) noexcept;
    void fire_weapon(const Vec3& aim_dir) noexcept;
    void trigger_shockwave() noexcept;
    void throw_flare(const Vec3& aim_dir) noexcept;
    void update_projectiles_and_flares(float dt) noexcept;
    void update_drones_and_boss(float dt) noexcept;
    void update_lighting_and_fx(float dt) noexcept;
    void render_hud(uint32_t width, uint32_t height) noexcept;

    MoonLiteEngine& engine_;
    CoreBreachTelemetry telemetry_{};

    // Core entities
    EntityId player_ent_{EntityId::null()};
    EntityId player_core_ent_{EntityId::null()};
    EntityId gate_ents_[3]{};
    EntityId boss_core_ent_{EntityId::null()};
    std::vector<BossPart> boss_parts_;
    std::vector<DestructibleBarrier> barriers_;
    std::vector<PatrolDrone> drones_;
    std::vector<PlayerBolt> bolts_;
    std::vector<Flare> flares_;
    std::vector<DashAfterimage> afterimages_;
    std::vector<LaserBeam> boss_lasers_;
    std::vector<Vec3> kill_pos_scratch_;

    // Player state
    Vec3 player_pos_{0.0f, 0.65f, 0.0f};
    Vec3 player_aim_{0.0f, 0.0f, -1.0f};
    WeaponType weapon_{WeaponType::PlasmaRifle};
    float fire_cooldown_{0.0f};
    float dash_timer_{0.0f};
    float dash_cooldown_{0.0f};
    Vec3 dash_dir_{0.0f, 0.0f, -1.0f};
    float shockwave_cooldown_{0.0f};
    float flare_cooldown_{0.0f};
    float damage_invuln_{0.0f};

    // Active shockwave / hit post-FX
    render::ParticleShockwave active_sw_{};
    float shockwave_visual_t_{0.0f};
    float chromatic_t_{0.0f};
    float victory_slowmo_t_{0.0f};

    // Boss state
    Vec3 boss_pos_{0.0f, 1.8f, -128.0f};
    float boss_fire_timer_{0.0f};
    float boss_spiral_angle_{0.0f};
    bool boss_phase2_triggered_{false};

    // Level & Inspector state
    float total_time_{0.0f};
    float zone_timer_{0.0f};
    float last_dt_{0.016f};
    bool inspector_open_{true};
    bool autoplay_{false};
    bool zone_spawned_[5]{false, false, false, false, false};
    uint32_t audio_emitter_{0};
};

} // namespace moonlite::core_breach
