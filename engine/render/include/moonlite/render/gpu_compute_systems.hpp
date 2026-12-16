#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::render {

// ---------------- 1. GPU Compute Particle System (up to 65,536 sparks) ----------------
struct alignas(16) GpuParticle {
    float pos_life[4]{0.0f, 0.0f, 0.0f, 0.0f};     // xyz = pos, w = life
    float vel_maxlife[4]{0.0f, 0.0f, 0.0f, 1.0f};  // xyz = vel, w = max_life
    float color_size[4]{1.0f, 0.6f, 0.2f, 0.12f};  // rgb = HDR emissive, a = size
};
static_assert(sizeof(GpuParticle) == 48);

struct ParticleShockwave {
    Vec3 center{0.0f, 0.0f, 0.0f};
    float radius{0.0f};
    float strength{0.0f};
};

class GpuParticleSystem {
public:
    static constexpr uint32_t kMaxParticles = 65536;

    VoidResult initialize(rhi::RhiDevice& device) noexcept;
    void emit_burst(const Vec3& origin, uint32_t count, const Vec3& color,
                    float speed_min, float speed_max, float size = 0.14f, float life = 0.85f) noexcept;
    void set_shockwave(const ParticleShockwave& sw) noexcept { shockwave_ = sw; }
    void step_and_render(rhi::RhiDevice& device,
                         rhi::RhiTextureHandle hdr_target,
                         rhi::RhiTextureHandle depth_target,
                         const Mat4& view_proj,
                         const Vec3& cam_right,
                         const Vec3& cam_up,
                         float dt) noexcept;

    uint32_t active_estimate() const noexcept { return active_estimate_; }
    uint32_t capacity() const noexcept { return capacity_; }
    void clear(rhi::RhiDevice& device) noexcept;

private:
    rhi::RhiBufferHandle sim_ubo_{};
    rhi::RhiBufferHandle render_ubo_{};
    rhi::RhiBufferHandle particle_buf_{};
    rhi::RhiBindGroupLayoutHandle sim_bgl_{};
    rhi::RhiBindGroupLayoutHandle render_bgl_{};
    rhi::RhiBindGroupHandle sim_bg_{};
    rhi::RhiBindGroupHandle render_bg_{};
    rhi::RhiPipelineHandle sim_pipe_{};
    rhi::RhiPipelineHandle render_pipe_{};

    std::vector<GpuParticle> staging_burst_;
    std::vector<GpuParticle> cpu_particles_;
    uint32_t capacity_{kMaxParticles};
    uint32_t write_cursor_{0};
    uint32_t high_water_{0};
    uint32_t active_estimate_{0};
    uint32_t rng_state_{0xA341316Cu};
    float sim_time_{0.0f};
    ParticleShockwave shockwave_{};
    bool initialized_{false};
};

// ---------------- 2. GPU Compute Swarm AI (Flow-Field + Boids, up to 2,048 agents) ----------------
struct alignas(16) GpuSwarmAgent {
    float pos_hp[4]{0.0f, 0.35f, 0.0f, 0.0f};      // xyz = pos, w = hp (<=0 dead)
    float vel_scale[4]{0.0f, 0.0f, 0.0f, 0.55f};   // xyz = vel, w = scale
    float color_state[4]{1.0f, 0.2f, 0.1f, 0.0f};  // rgb = neon core, a = hitFlash
};
static_assert(sizeof(GpuSwarmAgent) == 48);

class GpuSwarmSystem {
public:
    static constexpr uint32_t kMaxAgents = 2048;

    VoidResult initialize(rhi::RhiDevice& device,
                          rhi::RhiBufferHandle mesh_vb,
                          rhi::RhiBufferHandle mesh_ib,
                          uint32_t index_count) noexcept;

    void spawn_wave(rhi::RhiDevice& device, uint32_t count, const Vec3& center,
                    float spread_x, float spread_z, float hp, const Vec3& core_color) noexcept;
    void apply_radial_damage(rhi::RhiDevice& device, const Vec3& center, float radius, float damage,
                             float knockback, uint32_t& out_killed, std::vector<Vec3>& out_kill_positions) noexcept;
    void apply_ray_damage(rhi::RhiDevice& device, const Vec3& origin, const Vec3& dir,
                          float max_dist, float width, float damage, bool piercing,
                          uint32_t& out_killed, std::vector<Vec3>& out_kill_positions) noexcept;
    uint32_t check_player_contact(const Vec3& player_pos, float contact_radius) const noexcept;
    void clear(rhi::RhiDevice& device) noexcept;

    void step_and_render(rhi::RhiDevice& device,
                         rhi::RhiTextureHandle hdr_target,
                         rhi::RhiTextureHandle depth_target,
                         const Mat4& view_proj,
                         const Vec3& cam_pos,
                         const Vec3& player_pos,
                         const Vec3& light_dir,
                         float min_x, float max_x, float min_z, float max_z,
                         const ParticleShockwave& shockwave,
                         float shockwave_damage,
                         float move_speed,
                         uint32_t debug_view,
                         float dt) noexcept;

    uint32_t alive_count() const noexcept { return alive_count_; }
    uint32_t total_spawned() const noexcept { return agent_count_; }

private:
    void sync_cpu_shadow(float dt, const Vec3& player_pos,
                         float min_x, float max_x, float min_z, float max_z,
                         float move_speed) noexcept;

    rhi::RhiBufferHandle sim_ubo_{};
    rhi::RhiBufferHandle render_ubo_{};
    rhi::RhiBufferHandle agent_buf_{};
    rhi::RhiBufferHandle mesh_vb_{};
    rhi::RhiBufferHandle mesh_ib_{};
    uint32_t mesh_index_count_{0};
    rhi::RhiBindGroupLayoutHandle sim_bgl_{};
    rhi::RhiBindGroupLayoutHandle render_bgl_{};
    rhi::RhiBindGroupHandle sim_bg_{};
    rhi::RhiBindGroupHandle render_bg_{};
    rhi::RhiPipelineHandle sim_pipe_{};
    rhi::RhiPipelineHandle render_pipe_{};

    std::vector<GpuSwarmAgent> cpu_agents_; // Lightweight mirror for exact hit-test/particles
    uint32_t capacity_{kMaxAgents};
    uint32_t agent_count_{0};
    uint32_t alive_count_{0};
    uint32_t frame_seed_{1};
    uint32_t rng_state_{0x517CC1B7u};
    bool dirty_upload_{false};
    bool initialized_{false};
};

// ---------------- 3. GPU Compute Bullet-Hell + Coarse Player Collision (up to 4,096 bullets) ----------------
struct alignas(16) GpuBullet {
    float pos_life[4]{0.0f, 0.5f, 0.0f, 0.0f};    // xyz = pos, w = life
    float vel_radius[4]{0.0f, 0.0f, 0.0f, 0.25f}; // xyz = vel, w = radius
    float color_kind[4]{1.0f, 0.2f, 0.8f, 0.0f};  // rgb = HDR neon, a = 0 enemy / 1 deflected / 2 spiral
};
static_assert(sizeof(GpuBullet) == 48);

class GpuBulletSystem {
public:
    static constexpr uint32_t kMaxBullets = 4096;

    VoidResult initialize(rhi::RhiDevice& device) noexcept;

    void emit_spiral_ring(const Vec3& center, uint32_t count, float base_angle, float speed,
                          const Vec3& color, bool spiral_curve = true, float radius = 0.26f) noexcept;
    void emit_bullet(const Vec3& pos, const Vec3& vel, const Vec3& color,
                     float kind = 0.0f, float radius = 0.22f, float life = 4.5f) noexcept;
    void clear(rhi::RhiDevice& device) noexcept;

    // Steps GPU compute shader & renders HDR geometric bullets; returns coarse GPU/CPU hit count against player
    uint32_t step_and_render(rhi::RhiDevice& device,
                             rhi::RhiTextureHandle hdr_target,
                             rhi::RhiTextureHandle depth_target,
                             const Mat4& view_proj,
                             const Vec3& cam_right,
                             const Vec3& cam_up,
                             const Vec3& player_pos,
                             float player_radius,
                             bool player_invulnerable,
                             const ParticleShockwave& shockwave,
                             float arena_half_w,
                             float arena_half_d,
                             float dt,
                             bool readback_gpu_hits = false) noexcept;

    uint32_t active_count() const noexcept { return active_count_; }
    uint32_t last_gpu_hit_count() const noexcept { return last_gpu_hits_; }
    uint32_t last_deflected_count() const noexcept { return last_deflected_; }
    rhi::RhiBufferHandle hit_stats_buffer() const noexcept { return hit_stats_buf_; }

private:
    rhi::RhiBufferHandle sim_ubo_{};
    rhi::RhiBufferHandle render_ubo_{};
    rhi::RhiBufferHandle bullet_buf_{};
    rhi::RhiBufferHandle hit_stats_buf_{};
    rhi::RhiBindGroupLayoutHandle sim_bgl_{};
    rhi::RhiBindGroupLayoutHandle render_bgl_{};
    rhi::RhiBindGroupHandle sim_bg_{};
    rhi::RhiBindGroupHandle render_bg_{};
    rhi::RhiPipelineHandle sim_pipe_{};
    rhi::RhiPipelineHandle render_pipe_{};

    std::vector<GpuBullet> cpu_bullets_;
    uint32_t capacity_{kMaxBullets};
    uint32_t write_cursor_{0};
    uint32_t high_water_{0};
    uint32_t active_count_{0};
    uint32_t last_gpu_hits_{0};
    uint32_t last_deflected_{0};
    bool initialized_{false};
};

} // namespace moonlite::render
