#pragma once

#include "moonlite/anim/animator.hpp"
#include "moonlite/render/outdoor_systems.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/ui/ui_context.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace moonlite::windborne {

enum class IsleZone : uint8_t {
    WindbreathMeadow = 0,
    ShatteredMirrorBay = 1,
    CloudpiercerCanyon = 2,
    SkywardSanctum = 3,
    JourneyComplete = 4,
};

struct WindBeacon {
    Vec3 position{0.0f, 0.0f, 0.0f};
    float trigger_radius{16.0f};
    bool activated{false};
    EntityId pillar_entity{EntityId::null()};
    EntityId crystal_entity{EntityId::null()};
    EntityId beam_entity{EntityId::null()};
};

struct UpdraftColumn {
    Vec3 base_pos{0.0f, 0.0f, 0.0f};
    float radius{18.0f};
    float top_y{140.0f};
    float lift_accel{28.0f};
    bool active{false};
};

struct WindborneSummary {
    IsleZone final_zone{IsleZone::WindbreathMeadow};
    uint32_t beacons_activated{0};
    bool sanctum_reached{false};
    float peak_altitude{0.0f};
    float peak_airspeed{0.0f};
    uint32_t water_wakes_created{0};
    uint32_t peak_triangles{0};
    float avg_culled_percent{0.0f};
    double avg_cloud_ms{0.0};
    uint32_t draw_calls{0};
    bool gpu_executed{false};
};

// 《逐风之屿 / Windborne Isle》 — 3D Open-World Gliding & Exploration WebGPU Showcase
class WindborneGame {
public:
    VoidResult initialize(MoonLiteEngine& engine, bool autoplay = false) noexcept;
    void step(MoonLiteEngine& engine, float dt, const platform::InputSnapshot& input) noexcept;

    WindborneSummary summary() const noexcept;
    bool finished() const noexcept { return zone_ == IsleZone::JourneyComplete && victory_timer_ > 1.0f; }

private:
    void spawn_world_landmarks(MoonLiteEngine& engine) noexcept;
    void update_autoplay_steering(float dt, float& out_move_x, float& out_move_y,
                                  bool& out_jump, bool& out_dive) noexcept;
    void update_player_flight(MoonLiteEngine& engine, float dt,
                              float move_x, float move_y, bool jump_pressed, bool dive_held) noexcept;
    void update_beacons_and_zones(MoonLiteEngine& engine, float dt) noexcept;
    void render_world_inspector(MoonLiteEngine& engine, const platform::InputSnapshot& input) noexcept;

    render::OutdoorWorldRenderer outdoor_{};
    render::OutdoorEnvironment env_{};
    ui::UiContext ui_{};
    anim::Skeleton traveler_skel_{};
    anim::AnimatorStateMachine traveler_anim_{};

    bool autoplay_{false};
    IsleZone zone_{IsleZone::WindbreathMeadow};
    float elapsed_sec_{0.0f};
    float victory_timer_{0.0f};
    uint32_t frame_count_{0};

    // Player / Traveler state
    Vec3 player_pos_{0.0f, 34.0f, -155.0f};
    Vec3 player_vel_{0.0f, 0.0f, 0.0f};
    float player_yaw_{0.0f};      // 0 = facing +Z (north toward Bay & Sanctum)
    float player_pitch_{0.0f};
    float dive_energy_{0.0f};     // Kinetic energy built while diving (Shift)
    bool grounded_{true};
    bool gliding_{false};
    float wake_emit_cooldown_{0.0f};

    EntityId traveler_body_ent_{EntityId::null()};
    EntityId traveler_wing_l_{EntityId::null()};
    EntityId traveler_wing_r_{EntityId::null()};
    EntityId sanctum_ring_ent_{EntityId::null()};

    std::array<WindBeacon, 3> beacons_{};
    std::array<UpdraftColumn, 4> updrafts_{};
    uint32_t beacons_lit_{0};
    uint32_t chime_clip_id_{0};

    // Inspector UI state
    bool inspector_open_{true};
    bool manual_tod_override_{false};
    uint32_t prev_buttons_mask_{0};
    float freeze_orbit_angle_{0.0f};

    // Telemetry
    float peak_altitude_{0.0f};
    float peak_airspeed_{0.0f};
    uint32_t water_wakes_created_{0};
    uint32_t peak_triangles_{0};
    double culled_pct_accum_{0.0};
    double cloud_ms_accum_{0.0};
    uint32_t last_draw_calls_{0};
    bool last_gpu_exec_{false};
};

} // namespace moonlite::windborne
