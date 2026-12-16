#include "moonlite/render/gpu_compute_systems.hpp"
#include "moonlite/render/generated_shaders.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace moonlite::render {

namespace {

uint32_t xorshift32(uint32_t& s) noexcept {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

float rand01(uint32_t& s) noexcept {
    return static_cast<float>(xorshift32(s) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

struct alignas(16) ParticleSimUbo {
    float dt{0.016f};
    float gravity{-18.0f};
    float bounce{0.55f};
    uint32_t max_count{0};
    float shockwave_center_radius[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float shockwave_params[4]{0.0f, 0.6f, 0.0f, 0.0f};
};
static_assert(sizeof(ParticleSimUbo) == 48);

struct alignas(16) BillboardRenderUbo {
    Mat4 view_proj{Mat4::identity()};
    float cam_right[4]{1.0f, 0.0f, 0.0f, 0.0f};
    float cam_up[4]{0.0f, 1.0f, 0.0f, 0.0f};
};
static_assert(sizeof(BillboardRenderUbo) == 96);

struct alignas(16) SwarmSimUbo {
    float player_pos_dt[4]{0.0f, 0.0f, 0.0f, 0.016f};
    float arena_bounds[4]{-20.0f, 20.0f, -20.0f, 20.0f};
    float shockwave[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float shockwave_power[4]{0.0f, 0.0f, 6.0f, 1.1f};
    uint32_t counts[4]{0, 0, 0, 0};
};
static_assert(sizeof(SwarmSimUbo) == 80);

struct alignas(16) SwarmRenderUbo {
    Mat4 view_proj{Mat4::identity()};
    float cam_pos_time[4]{0.0f, 12.0f, 10.0f, 0.0f};
    float light_dir_dbg[4]{0.4f, 0.85f, 0.35f, 0.0f};
};
static_assert(sizeof(SwarmRenderUbo) == 96);

struct alignas(16) BulletSimUbo {
    float player_pos_radius[4]{0.0f, 0.5f, 0.0f, 0.55f};
    float shockwave[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float sim_params[4]{0.016f, 0.0f, 40.0f, 80.0f};
    uint32_t counts[4]{0, 0, 0, 0};
};
static_assert(sizeof(BulletSimUbo) == 64);

} // namespace

// ======================== GpuParticleSystem ========================

VoidResult GpuParticleSystem::initialize(rhi::RhiDevice& device) noexcept {
    capacity_ = device.capabilities().is_software_adapter() ? 64u : kMaxParticles;
    sim_ubo_ = device.create_buffer({
        "ParticleSimUBO", sizeof(ParticleSimUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    render_ubo_ = device.create_buffer({
        "ParticleRenderUBO", sizeof(BillboardRenderUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    particle_buf_ = device.create_buffer({
        "GpuParticlesStorage", kMaxParticles * sizeof(GpuParticle),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});

    constexpr uint32_t kVisC = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    constexpr uint32_t kVisV = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex);

    sim_bgl_ = device.create_bind_group_layout({
        "ParticleSimBGL",
        {
            {0, kVisC, rhi::BindingKind::UniformBuffer, sizeof(ParticleSimUbo)},
            {1, kVisC, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    sim_bg_ = device.create_bind_group({
        "ParticleSimBG", sim_bgl_,
        {
            {0, sim_ubo_, 0, sizeof(ParticleSimUbo), {}, {}},
            {1, particle_buf_, 0, 0, {}, {}},
        },
    });

    render_bgl_ = device.create_bind_group_layout({
        "ParticleRenderBGL",
        {
            {0, kVisV, rhi::BindingKind::UniformBuffer, sizeof(BillboardRenderUbo)},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    render_bg_ = device.create_bind_group({
        "ParticleRenderBG", render_bgl_,
        {
            {0, render_ubo_, 0, sizeof(BillboardRenderUbo), {}, {}},
            {1, particle_buf_, 0, 0, {}, {}},
        },
    });

    auto r_sim = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuParticlesSimPipe", shaders::kGpuParticlesSimWgsl, "", "", "cs_main", true, 0x01, 0,
        {sim_bgl_}, {}, rhi::TextureFormat::RGBA16Float, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_ren = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuParticlesRenderPipe", shaders::kGpuParticlesRenderWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {render_bgl_}, {}, rhi::TextureFormat::RGBA16Float, true, rhi::TextureFormat::Depth32Float,
        false, false, false, false, false, true});
    if (!r_sim || !r_ren) {
        return make_error(ErrorCode::InternalError, "failed to create GPU particle pipelines");
    }
    sim_pipe_ = *r_sim;
    render_pipe_ = *r_ren;
    staging_burst_.reserve(4096);
    initialized_ = true;
    return {};
}

void GpuParticleSystem::emit_burst(const Vec3& origin, uint32_t count, const Vec3& color,
                                   float speed_min, float speed_max, float size, float life) noexcept {
    if (!initialized_ || count == 0) return;
    const uint32_t clamped = (capacity_ < kMaxParticles)
                                 ? std::min<uint32_t>(count, std::min<uint32_t>(capacity_, std::max<uint32_t>(12u, count / 8u)))
                                 : std::min<uint32_t>(count, 8192u);
    for (uint32_t i = 0; i < clamped; ++i) {
        const float theta = rand01(rng_state_) * 6.2831853f;
        const float elev = (rand01(rng_state_) * 0.85f + 0.12f) * 1.5707963f;
        const float spd = speed_min + rand01(rng_state_) * (speed_max - speed_min);
        const float ce = std::cos(elev);
        const float vx = std::cos(theta) * ce * spd;
        const float vy = std::sin(elev) * spd + 2.0f;
        const float vz = std::sin(theta) * ce * spd;
        const float p_life = life * (0.65f + rand01(rng_state_) * 0.65f);
        const float jitter = 0.8f + rand01(rng_state_) * 0.4f;

        GpuParticle p;
        p.pos_life[0] = origin.x + (rand01(rng_state_) - 0.5f) * 0.25f;
        p.pos_life[1] = std::max(0.1f, origin.y + rand01(rng_state_) * 0.3f);
        p.pos_life[2] = origin.z + (rand01(rng_state_) - 0.5f) * 0.25f;
        p.pos_life[3] = p_life;
        p.vel_maxlife[0] = vx;
        p.vel_maxlife[1] = vy;
        p.vel_maxlife[2] = vz;
        p.vel_maxlife[3] = p_life;
        p.color_size[0] = color.x * jitter;
        p.color_size[1] = color.y * jitter;
        p.color_size[2] = color.z * jitter;
        p.color_size[3] = size * (0.7f + rand01(rng_state_) * 0.6f);
        staging_burst_.push_back(p);
    }
    active_estimate_ = std::min<uint32_t>(capacity_, active_estimate_ + clamped);
}

void GpuParticleSystem::clear(rhi::RhiDevice& device) noexcept {
    staging_burst_.clear();
    write_cursor_ = 0;
    high_water_ = 0;
    active_estimate_ = 0;
    if (initialized_) {
        std::vector<GpuParticle> zeros(256);
        (void)device.write_buffer(particle_buf_, 0, std::as_bytes(std::span{zeros}));
    }
}

void GpuParticleSystem::step_and_render(rhi::RhiDevice& device,
                                        rhi::RhiTextureHandle hdr_target,
                                        rhi::RhiTextureHandle depth_target,
                                        const Mat4& view_proj,
                                        const Vec3& cam_right,
                                        const Vec3& cam_up,
                                        float dt) noexcept {
    if (!initialized_ || !device.capabilities().supports_storage_buffers) return;
    sim_time_ += dt;

    // The device can become available after initialize() on async WebGPU hosts; apply the
    // software-rasterizer capacity budget lazily at the first real step.
    if (capacity_ == kMaxParticles && device.capabilities().is_software_adapter()) {
        capacity_ = 64u;
        if (write_cursor_ >= capacity_) write_cursor_ = 0;
        high_water_ = std::min(high_water_, capacity_);
    }
    const bool software_particles = capacity_ < kMaxParticles;
    if (software_particles && cpu_particles_.size() != capacity_) {
        cpu_particles_.assign(capacity_, GpuParticle{});
    }

    // Upload newly emitted particle bursts into ring slots of particle_buf_
    if (!staging_burst_.empty()) {
        size_t offset = 0;
        while (offset < staging_burst_.size()) {
            const uint32_t space = capacity_ - write_cursor_;
            const size_t chunk = std::min<size_t>(staging_burst_.size() - offset, space);
            if (software_particles) {
                for (size_t k = 0; k < chunk; ++k) {
                    cpu_particles_[write_cursor_ + static_cast<uint32_t>(k)] = staging_burst_[offset + k];
                }
            } else {
                (void)device.write_buffer(
                    particle_buf_,
                    static_cast<uint64_t>(write_cursor_) * sizeof(GpuParticle),
                    std::as_bytes(std::span<const GpuParticle>(staging_burst_.data() + offset, chunk)));
            }
            write_cursor_ = (write_cursor_ + static_cast<uint32_t>(chunk)) % capacity_;
            high_water_ = std::min<uint32_t>(capacity_, std::max<uint32_t>(high_water_, write_cursor_ == 0 ? capacity_ : write_cursor_));
            offset += chunk;
        }
        staging_burst_.clear();
    }

    if (high_water_ == 0) return;

    if (software_particles) {
        // CPU integration + a single tiny upload avoids a compute dispatch on software rasterizers.
        const float sdt = std::clamp(dt, 0.0f, 0.05f);
        const float sw_r = shockwave_.radius;
        const float sw_s = shockwave_.strength;
        for (uint32_t i = 0; i < high_water_; ++i) {
            GpuParticle& p = cpu_particles_[i];
            if (p.pos_life[3] <= 0.0f) continue;
            p.vel_maxlife[1] += -18.0f * sdt;
            if (sw_r > 0.01f && sw_s > 0.01f) {
                const float dx = p.pos_life[0] - shockwave_.center.x;
                const float dy = p.pos_life[1] - shockwave_.center.y;
                const float dz = p.pos_life[2] - shockwave_.center.z;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist < sw_r) {
                    const float falloff = 1.0f - dist / sw_r;
                    const float inv = dist > 0.001f ? 1.0f / dist : 0.0f;
                    p.vel_maxlife[0] += (dx * inv * sw_s + (dist > 0.001f ? 0.0f : 0.0f)) * falloff * sdt * 12.0f;
                    p.vel_maxlife[1] += (dy * inv * sw_s + sw_s * 0.45f) * falloff * sdt * 12.0f;
                    p.vel_maxlife[2] += dz * inv * sw_s * falloff * sdt * 12.0f;
                }
            }
            const float drag = std::clamp(1.0f - 0.55f * sdt, 0.0f, 1.0f);
            p.vel_maxlife[0] *= drag;
            p.vel_maxlife[1] *= drag;
            p.vel_maxlife[2] *= drag;
            p.pos_life[0] += p.vel_maxlife[0] * sdt;
            p.pos_life[1] += p.vel_maxlife[1] * sdt;
            p.pos_life[2] += p.vel_maxlife[2] * sdt;
            if (p.pos_life[1] < 0.05f) {
                p.pos_life[1] = 0.05f;
                if (p.vel_maxlife[1] < 0.0f) {
                    p.vel_maxlife[1] = -p.vel_maxlife[1] * 0.55f;
                    p.vel_maxlife[0] *= 0.78f;
                    p.vel_maxlife[2] *= 0.78f;
                }
            }
            p.pos_life[3] -= sdt;
        }
        (void)device.write_buffer(particle_buf_, 0,
                                  std::as_bytes(std::span<const GpuParticle>(cpu_particles_.data(), high_water_)));
    } else {
        ParticleSimUbo su;
        su.dt = std::clamp(dt, 0.0f, 0.05f);
        su.gravity = -18.0f;
        su.bounce = 0.55f;
        su.max_count = high_water_;
        su.shockwave_center_radius[0] = shockwave_.center.x;
        su.shockwave_center_radius[1] = shockwave_.center.y;
        su.shockwave_center_radius[2] = shockwave_.center.z;
        su.shockwave_center_radius[3] = shockwave_.radius;
        su.shockwave_params[0] = shockwave_.strength;
        su.shockwave_params[1] = 0.55f;
        su.shockwave_params[2] = sim_time_;
        (void)device.write_buffer(sim_ubo_, 0, std::as_bytes(std::span{&su, 1}));

        const rhi::RhiBindGroupHandle sim_bgs[1] = {sim_bg_};
        (void)device.submit_compute_pass(sim_pipe_, sim_bgs, (high_water_ + 63u) / 64u, 1, 1);
    }

    BillboardRenderUbo ru;
    ru.view_proj = view_proj;
    ru.cam_right[0] = cam_right.x; ru.cam_right[1] = cam_right.y; ru.cam_right[2] = cam_right.z;
    ru.cam_up[0] = cam_up.x; ru.cam_up[1] = cam_up.y; ru.cam_up[2] = cam_up.z;
    (void)device.write_buffer(render_ubo_, 0, std::as_bytes(std::span{&ru, 1}));

    rhi::RenderPassSubmitDesc rp;
    rp.pipeline = render_pipe_;
    rp.bind_groups = {render_bg_};
    rp.index_count = 6;
    rp.instance_count = high_water_;
    rp.color_target = hdr_target;
    rp.depth_target = depth_target;
    rp.clear_color = false;
    rp.clear_depth = false;
    (void)device.submit_render_pass(rp);

    // Decay estimated active particle count smoothly
    if (active_estimate_ > 0) {
        const uint32_t decay = std::max(1u, static_cast<uint32_t>(float(active_estimate_) * dt * 0.9f));
        active_estimate_ = (active_estimate_ > decay) ? (active_estimate_ - decay) : 0u;
    }
    shockwave_.radius = 0.0f;
    shockwave_.strength = 0.0f;
}

// ======================== GpuSwarmSystem ========================

VoidResult GpuSwarmSystem::initialize(rhi::RhiDevice& device,
                                      rhi::RhiBufferHandle mesh_vb,
                                      rhi::RhiBufferHandle mesh_ib,
                                      uint32_t index_count) noexcept {
    mesh_vb_ = mesh_vb;
    mesh_ib_ = mesh_ib;
    mesh_index_count_ = index_count;

    sim_ubo_ = device.create_buffer({
        "SwarmSimUBO", sizeof(SwarmSimUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    render_ubo_ = device.create_buffer({
        "SwarmRenderUBO", sizeof(SwarmRenderUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    agent_buf_ = device.create_buffer({
        "GpuSwarmStorage", kMaxAgents * sizeof(GpuSwarmAgent),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});

    constexpr uint32_t kVisC = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    constexpr uint32_t kVisVF = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex) |
                                static_cast<uint32_t>(rhi::ShaderVisibility::Fragment);

    sim_bgl_ = device.create_bind_group_layout({
        "SwarmSimBGL",
        {
            {0, kVisC, rhi::BindingKind::UniformBuffer, sizeof(SwarmSimUbo)},
            {1, kVisC, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    sim_bg_ = device.create_bind_group({
        "SwarmSimBG", sim_bgl_,
        {
            {0, sim_ubo_, 0, sizeof(SwarmSimUbo), {}, {}},
            {1, agent_buf_, 0, 0, {}, {}},
        },
    });

    render_bgl_ = device.create_bind_group_layout({
        "SwarmRenderBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(SwarmRenderUbo)},
            {1, static_cast<uint32_t>(rhi::ShaderVisibility::Vertex), rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    render_bg_ = device.create_bind_group({
        "SwarmRenderBG", render_bgl_,
        {
            {0, render_ubo_, 0, sizeof(SwarmRenderUbo), {}, {}},
            {1, agent_buf_, 0, 0, {}, {}},
        },
    });

    rhi::VertexBufferLayoutDesc vlayout{
        sizeof(float) * 8,
        {
            {rhi::VertexAttribFormat::Float32x3, 0, 0},
            {rhi::VertexAttribFormat::Float32x3, sizeof(float) * 3, 1},
            {rhi::VertexAttribFormat::Float32x2, sizeof(float) * 6, 2},
        },
    };

    auto r_sim = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuSwarmSimPipe", shaders::kGpuSwarmSimWgsl, "", "", "cs_main", true, 0x01, 0,
        {sim_bgl_}, {}, rhi::TextureFormat::RGBA16Float, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_ren = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuSwarmRenderPipe", shaders::kGpuSwarmRenderWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {render_bgl_}, {vlayout}, rhi::TextureFormat::RGBA16Float, true, rhi::TextureFormat::Depth32Float,
        true, true, false, false, false, false});
    if (!r_sim || !r_ren) {
        return make_error(ErrorCode::InternalError, "failed to create GPU swarm pipelines");
    }
    sim_pipe_ = *r_sim;
    render_pipe_ = *r_ren;
    capacity_ = device.capabilities().is_software_adapter() ? 96u : kMaxAgents;
    cpu_agents_.reserve(capacity_);
    initialized_ = true;
    return {};
}

void GpuSwarmSystem::spawn_wave(rhi::RhiDevice& /*device*/, uint32_t count, const Vec3& center,
                                float spread_x, float spread_z, float hp, const Vec3& core_color) noexcept {
    if (!initialized_) return;
    const uint32_t room = capacity_ - static_cast<uint32_t>(cpu_agents_.size());
    const uint32_t n = std::min(count, room);
    for (uint32_t i = 0; i < n; ++i) {
        GpuSwarmAgent a;
        a.pos_hp[0] = center.x + (rand01(rng_state_) - 0.5f) * spread_x;
        a.pos_hp[1] = 0.35f;
        a.pos_hp[2] = center.z + (rand01(rng_state_) - 0.5f) * spread_z;
        a.pos_hp[3] = hp;
        a.vel_scale[0] = (rand01(rng_state_) - 0.5f) * 2.0f;
        a.vel_scale[1] = 0.0f;
        a.vel_scale[2] = (rand01(rng_state_) - 0.5f) * 2.0f;
        a.vel_scale[3] = 0.42f + rand01(rng_state_) * 0.22f;
        a.color_state[0] = core_color.x;
        a.color_state[1] = core_color.y;
        a.color_state[2] = core_color.z;
        a.color_state[3] = 0.0f;
        cpu_agents_.push_back(a);
    }
    agent_count_ = static_cast<uint32_t>(cpu_agents_.size());
    alive_count_ += n;
    dirty_upload_ = true;
}

void GpuSwarmSystem::apply_radial_damage(rhi::RhiDevice& /*device*/, const Vec3& center, float radius,
                                         float damage, float knockback, uint32_t& out_killed,
                                         std::vector<Vec3>& out_kill_positions) noexcept {
    out_killed = 0;
    const float r2 = radius * radius;
    bool changed = false;
    for (auto& a : cpu_agents_) {
        if (a.pos_hp[3] <= 0.0f) continue;
        const float dx = a.pos_hp[0] - center.x;
        const float dz = a.pos_hp[2] - center.z;
        const float d2 = dx * dx + dz * dz;
        if (d2 <= r2) {
            const float dist = std::sqrt(std::max(0.0001f, d2));
            const float falloff = 1.0f - (dist / radius);
            a.vel_scale[0] += (dx / dist) * knockback * falloff;
            a.vel_scale[2] += (dz / dist) * knockback * falloff;
            a.pos_hp[3] -= damage * (0.4f + 0.6f * falloff);
            a.color_state[3] = 1.0f;
            changed = true;
            if (a.pos_hp[3] <= 0.0f) {
                a.pos_hp[3] = 0.0f;
                ++out_killed;
                if (alive_count_ > 0) --alive_count_;
                if (out_kill_positions.size() < 64) {
                    out_kill_positions.push_back({a.pos_hp[0], 0.4f, a.pos_hp[2]});
                }
            }
        }
    }
    if (changed) dirty_upload_ = true;
}

void GpuSwarmSystem::apply_ray_damage(rhi::RhiDevice& /*device*/, const Vec3& origin, const Vec3& dir,
                                      float max_dist, float width, float damage, bool piercing,
                                      uint32_t& out_killed, std::vector<Vec3>& out_kill_positions) noexcept {
    out_killed = 0;
    const float w2 = width * width;
    bool changed = false;
    for (auto& a : cpu_agents_) {
        if (a.pos_hp[3] <= 0.0f) continue;
        const float rx = a.pos_hp[0] - origin.x;
        const float rz = a.pos_hp[2] - origin.z;
        const float proj = rx * dir.x + rz * dir.z;
        if (proj < 0.0f || proj > max_dist) continue;
        const float px = rx - dir.x * proj;
        const float pz = rz - dir.z * proj;
        if (px * px + pz * pz <= w2) {
            a.pos_hp[3] -= damage;
            a.color_state[3] = 1.0f;
            changed = true;
            if (a.pos_hp[3] <= 0.0f) {
                a.pos_hp[3] = 0.0f;
                ++out_killed;
                if (alive_count_ > 0) --alive_count_;
                if (out_kill_positions.size() < 32) {
                    out_kill_positions.push_back({a.pos_hp[0], 0.4f, a.pos_hp[2]});
                }
            }
            if (!piercing) break;
        }
    }
    if (changed) dirty_upload_ = true;
}

uint32_t GpuSwarmSystem::check_player_contact(const Vec3& player_pos, float contact_radius) const noexcept {
    const float r2 = contact_radius * contact_radius;
    uint32_t hits = 0;
    for (const auto& a : cpu_agents_) {
        if (a.pos_hp[3] <= 0.0f) continue;
        const float dx = a.pos_hp[0] - player_pos.x;
        const float dz = a.pos_hp[2] - player_pos.z;
        if (dx * dx + dz * dz <= r2) ++hits;
    }
    return hits;
}

void GpuSwarmSystem::clear(rhi::RhiDevice& /*device*/) noexcept {
    cpu_agents_.clear();
    agent_count_ = 0;
    alive_count_ = 0;
    dirty_upload_ = false;
}

void GpuSwarmSystem::sync_cpu_shadow(float dt, const Vec3& player_pos,
                                     float min_x, float max_x, float min_z, float max_z,
                                     float move_speed) noexcept {
    for (size_t i = 0; i < cpu_agents_.size(); ++i) {
        auto& a = cpu_agents_[i];
        if (a.pos_hp[3] <= 0.0f) continue;
        const float tx = player_pos.x - a.pos_hp[0];
        const float tz = player_pos.z - a.pos_hp[2];
        const float len = std::sqrt(tx * tx + tz * tz + 0.0001f);
        const float sx = tx / len;
        const float sz = tz / len;
        const float swirl = ((i & 1u) == 0u ? 0.25f : -0.25f);
        const float dvx = (sx - sz * swirl) * move_speed;
        const float dvz = (sz + sx * swirl) * move_speed;
        a.vel_scale[0] += (dvx - a.vel_scale[0]) * std::min(1.0f, dt * 3.5f);
        a.vel_scale[2] += (dvz - a.vel_scale[2]) * std::min(1.0f, dt * 3.5f);
        a.pos_hp[0] = std::clamp(a.pos_hp[0] + a.vel_scale[0] * dt, min_x, max_x);
        a.pos_hp[2] = std::clamp(a.pos_hp[2] + a.vel_scale[2] * dt, min_z, max_z);
        a.color_state[3] = std::max(0.0f, a.color_state[3] - dt * 4.0f);
    }
}

void GpuSwarmSystem::step_and_render(rhi::RhiDevice& device,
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
                                     float dt) noexcept {
    if (!initialized_ || agent_count_ == 0 || !device.capabilities().supports_storage_buffers) {
        if (initialized_ && capacity_ == kMaxAgents && device.capabilities().is_software_adapter()) {
            capacity_ = 96u;
        }
        return;
    }

    if (capacity_ == kMaxAgents && device.capabilities().is_software_adapter()) {
        capacity_ = 96u;
        if (cpu_agents_.size() > capacity_) {
            cpu_agents_.resize(capacity_);
            agent_count_ = capacity_;
            alive_count_ = 0;
            for (const auto& a : cpu_agents_) if (a.pos_hp[3] > 0.0f) ++alive_count_;
        }
    }

    sync_cpu_shadow(dt, player_pos, min_x, max_x, min_z, max_z, move_speed);
    if (dirty_upload_) {
        (void)device.write_buffer(agent_buf_, 0, std::as_bytes(std::span{cpu_agents_}));
        dirty_upload_ = false;
    }

    SwarmSimUbo su;
    su.player_pos_dt[0] = player_pos.x;
    su.player_pos_dt[1] = player_pos.y;
    su.player_pos_dt[2] = player_pos.z;
    su.player_pos_dt[3] = std::clamp(dt, 0.0f, 0.05f);
    su.arena_bounds[0] = min_x;
    su.arena_bounds[1] = max_x;
    su.arena_bounds[2] = min_z;
    su.arena_bounds[3] = max_z;
    su.shockwave[0] = shockwave.center.x;
    su.shockwave[1] = shockwave.center.y;
    su.shockwave[2] = shockwave.center.z;
    su.shockwave[3] = shockwave.radius;
    su.shockwave_power[0] = shockwave.strength;
    su.shockwave_power[1] = shockwave_damage;
    su.shockwave_power[2] = move_speed;
    su.shockwave_power[3] = 1.15f;
    su.counts[0] = agent_count_;
    su.counts[1] = ++frame_seed_;
    (void)device.write_buffer(sim_ubo_, 0, std::as_bytes(std::span{&su, 1}));

    const rhi::RhiBindGroupHandle sim_bgs[1] = {sim_bg_};
    (void)device.submit_compute_pass(sim_pipe_, sim_bgs, (agent_count_ + 63u) / 64u, 1, 1);

    SwarmRenderUbo ru;
    ru.view_proj = view_proj;
    ru.cam_pos_time[0] = cam_pos.x;
    ru.cam_pos_time[1] = cam_pos.y;
    ru.cam_pos_time[2] = cam_pos.z;
    ru.cam_pos_time[3] = static_cast<float>(frame_seed_) * 0.016f;
    ru.light_dir_dbg[0] = light_dir.x;
    ru.light_dir_dbg[1] = light_dir.y;
    ru.light_dir_dbg[2] = light_dir.z;
    ru.light_dir_dbg[3] = static_cast<float>(debug_view);
    (void)device.write_buffer(render_ubo_, 0, std::as_bytes(std::span{&ru, 1}));

    rhi::RenderPassSubmitDesc rp;
    rp.pipeline = render_pipe_;
    rp.bind_groups = {render_bg_};
    rp.vertex_buffer = mesh_vb_;
    rp.index_buffer = mesh_ib_;
    rp.index_count = mesh_index_count_;
    rp.instance_count = agent_count_;
    rp.color_target = hdr_target;
    rp.depth_target = depth_target;
    rp.clear_color = false;
    rp.clear_depth = false;
    (void)device.submit_render_pass(rp);
}

// ======================== GpuBulletSystem ========================

VoidResult GpuBulletSystem::initialize(rhi::RhiDevice& device) noexcept {
    capacity_ = device.capabilities().is_software_adapter() ? 128u : kMaxBullets;
    sim_ubo_ = device.create_buffer({
        "BulletSimUBO", sizeof(BulletSimUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    render_ubo_ = device.create_buffer({
        "BulletRenderUBO", sizeof(BillboardRenderUbo),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    bullet_buf_ = device.create_buffer({
        "GpuBulletsStorage", kMaxBullets * sizeof(GpuBullet),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    hit_stats_buf_ = device.create_buffer({
        "BulletHitStats", 16,
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst) |
            static_cast<uint32_t>(rhi::BufferUsage::CopySrc),
        {}, false});

    constexpr uint32_t kVisC = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    constexpr uint32_t kVisV = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex);

    sim_bgl_ = device.create_bind_group_layout({
        "BulletSimBGL",
        {
            {0, kVisC, rhi::BindingKind::UniformBuffer, sizeof(BulletSimUbo)},
            {1, kVisC, rhi::BindingKind::StorageBuffer, 0},
            {2, kVisC, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    sim_bg_ = device.create_bind_group({
        "BulletSimBG", sim_bgl_,
        {
            {0, sim_ubo_, 0, sizeof(BulletSimUbo), {}, {}},
            {1, bullet_buf_, 0, 0, {}, {}},
            {2, hit_stats_buf_, 0, 0, {}, {}},
        },
    });

    render_bgl_ = device.create_bind_group_layout({
        "BulletRenderBGL",
        {
            {0, kVisV, rhi::BindingKind::UniformBuffer, sizeof(BillboardRenderUbo)},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    render_bg_ = device.create_bind_group({
        "BulletRenderBG", render_bgl_,
        {
            {0, render_ubo_, 0, sizeof(BillboardRenderUbo), {}, {}},
            {1, bullet_buf_, 0, 0, {}, {}},
        },
    });

    auto r_sim = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuBulletsSimPipe", shaders::kGpuBulletsSimWgsl, "", "", "cs_main", true, 0x01, 0,
        {sim_bgl_}, {}, rhi::TextureFormat::RGBA16Float, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_ren = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuBulletsRenderPipe", shaders::kGpuBulletsRenderWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {render_bgl_}, {}, rhi::TextureFormat::RGBA16Float, true, rhi::TextureFormat::Depth32Float,
        false, false, false, false, false, true});
    if (!r_sim || !r_ren) {
        return make_error(ErrorCode::InternalError, "failed to create GPU bullet pipelines");
    }
    sim_pipe_ = *r_sim;
    render_pipe_ = *r_ren;
    cpu_bullets_.assign(capacity_, GpuBullet{});
    initialized_ = true;
    return {};
}

void GpuBulletSystem::emit_bullet(const Vec3& pos, const Vec3& vel, const Vec3& color,
                                  float kind, float radius, float life) noexcept {
    if (!initialized_) return;
    GpuBullet& b = cpu_bullets_[write_cursor_];
    b.pos_life[0] = pos.x; b.pos_life[1] = pos.y; b.pos_life[2] = pos.z; b.pos_life[3] = life;
    b.vel_radius[0] = vel.x; b.vel_radius[1] = vel.y; b.vel_radius[2] = vel.z; b.vel_radius[3] = radius;
    b.color_kind[0] = color.x; b.color_kind[1] = color.y; b.color_kind[2] = color.z; b.color_kind[3] = kind;
    write_cursor_ = (write_cursor_ + 1u) % capacity_;
    high_water_ = std::min<uint32_t>(capacity_, std::max<uint32_t>(high_water_, write_cursor_ == 0 ? capacity_ : write_cursor_));
}

void GpuBulletSystem::emit_spiral_ring(const Vec3& center, uint32_t count, float base_angle, float speed,
                                       const Vec3& color, bool spiral_curve, float radius) noexcept {
    if (!initialized_ || count == 0) return;
    const uint32_t n = std::min(count, capacity_);
    const float step = 6.2831853f / static_cast<float>(n);
    for (uint32_t i = 0; i < n; ++i) {
        const float a = base_angle + step * static_cast<float>(i);
        emit_bullet(
            {center.x + std::cos(a) * 1.4f, 0.7f, center.z + std::sin(a) * 1.4f},
            {std::cos(a) * speed, 0.0f, std::sin(a) * speed},
            color,
            spiral_curve ? 2.0f : 0.0f,
            radius,
            4.8f);
    }
}

void GpuBulletSystem::clear(rhi::RhiDevice& device) noexcept {
    for (auto& b : cpu_bullets_) b.pos_life[3] = 0.0f;
    write_cursor_ = 0;
    high_water_ = 0;
    active_count_ = 0;
    if (initialized_) {
        (void)device.write_buffer(bullet_buf_, 0, std::as_bytes(std::span{cpu_bullets_}));
    }
}

uint32_t GpuBulletSystem::step_and_render(rhi::RhiDevice& device,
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
                                          bool readback_gpu_hits) noexcept {
    if (!initialized_ || !device.capabilities().supports_storage_buffers) return 0;
    if (capacity_ == kMaxBullets && device.capabilities().is_software_adapter()) {
        capacity_ = 128u;
        if (cpu_bullets_.size() > capacity_) cpu_bullets_.resize(capacity_);
        if (capacity_ > 0) write_cursor_ %= capacity_;
        high_water_ = std::min(high_water_, capacity_);
    }
    if (high_water_ == 0) return 0;

    // Upload current bullet ring & zero hitStats before GPU compute dispatch
    const uint32_t upload_count = std::min<uint32_t>(high_water_, static_cast<uint32_t>(cpu_bullets_.size()));
    (void)device.write_buffer(bullet_buf_, 0,
                              std::as_bytes(std::span<const GpuBullet>(cpu_bullets_.data(), upload_count)));
    const uint32_t zero_stats[4]{0, 0, 0, 0};
    (void)device.write_buffer(hit_stats_buf_, 0, std::as_bytes(std::span{zero_stats}));

    BulletSimUbo su;
    su.player_pos_radius[0] = player_pos.x;
    su.player_pos_radius[1] = player_pos.y;
    su.player_pos_radius[2] = player_pos.z;
    su.player_pos_radius[3] = player_radius;
    su.shockwave[0] = shockwave.center.x;
    su.shockwave[1] = shockwave.center.y;
    su.shockwave[2] = shockwave.center.z;
    su.shockwave[3] = shockwave.radius;
    su.sim_params[0] = std::clamp(dt, 0.0f, 0.05f);
    su.sim_params[1] = player_invulnerable ? 1.0f : 0.0f;
    su.sim_params[2] = arena_half_w;
    su.sim_params[3] = arena_half_d;
    su.counts[0] = high_water_;
    (void)device.write_buffer(sim_ubo_, 0, std::as_bytes(std::span{&su, 1}));

    const rhi::RhiBindGroupHandle sim_bgs[1] = {sim_bg_};
    (void)device.submit_compute_pass(sim_pipe_, sim_bgs, (high_water_ + 63u) / 64u, 1, 1);

    BillboardRenderUbo ru;
    ru.view_proj = view_proj;
    ru.cam_right[0] = cam_right.x; ru.cam_right[1] = cam_right.y; ru.cam_right[2] = cam_right.z;
    ru.cam_up[0] = cam_up.x; ru.cam_up[1] = cam_up.y; ru.cam_up[2] = cam_up.z;
    (void)device.write_buffer(render_ubo_, 0, std::as_bytes(std::span{&ru, 1}));

    rhi::RenderPassSubmitDesc rp;
    rp.pipeline = render_pipe_;
    rp.bind_groups = {render_bg_};
    rp.index_count = 6;
    rp.instance_count = high_water_;
    rp.color_target = hdr_target;
    rp.depth_target = depth_target;
    rp.clear_color = false;
    rp.clear_depth = false;
    (void)device.submit_render_pass(rp);

    // Mirror deterministic step on CPU so game logic avoids stalling the GPU queue every frame
    uint32_t alive = 0;
    uint32_t cpu_hits = 0;
    uint32_t deflected = 0;
    const float clamped_dt = std::clamp(dt, 0.0f, 0.05f);
    for (uint32_t i = 0; i < high_water_; ++i) {
        auto& b = cpu_bullets_[i];
        if (b.pos_life[3] <= 0.0f) continue;
        if (b.color_kind[3] > 1.5f) {
            const float ang = 0.65f * clamped_dt;
            const float ca = std::cos(ang), sa = std::sin(ang);
            const float vx = b.vel_radius[0], vz = b.vel_radius[2];
            b.vel_radius[0] = vx * ca - vz * sa;
            b.vel_radius[2] = vx * sa + vz * ca;
        }
        if (shockwave.radius > 0.01f && (b.color_kind[3] < 0.5f || b.color_kind[3] > 1.5f)) {
            const float dx = b.pos_life[0] - shockwave.center.x;
            const float dz = b.pos_life[2] - shockwave.center.z;
            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist < shockwave.radius) {
                const float inv = dist > 0.001f ? (1.0f / dist) : 1.0f;
                b.vel_radius[0] = dx * inv * 20.0f;
                b.vel_radius[2] = dz * inv * 20.0f;
                b.color_kind[0] = 0.25f; b.color_kind[1] = 1.8f; b.color_kind[2] = 2.5f; b.color_kind[3] = 1.0f;
                b.pos_life[3] = std::min(b.pos_life[3], 1.2f);
                ++deflected;
            }
        }
        b.pos_life[0] += b.vel_radius[0] * clamped_dt;
        b.pos_life[2] += b.vel_radius[2] * clamped_dt;
        b.pos_life[3] -= clamped_dt;
        if (std::abs(b.pos_life[0]) > arena_half_w || std::abs(b.pos_life[2]) > arena_half_d) {
            b.pos_life[3] = 0.0f;
            continue;
        }
        if ((b.color_kind[3] < 0.5f || b.color_kind[3] > 1.5f) && !player_invulnerable) {
            const float dx = b.pos_life[0] - player_pos.x;
            const float dz = b.pos_life[2] - player_pos.z;
            const float hr = player_radius + b.vel_radius[3];
            if (dx * dx + dz * dz <= hr * hr) {
                b.pos_life[3] = 0.0f;
                ++cpu_hits;
                continue;
            }
        }
        if (b.pos_life[3] > 0.0f) ++alive;
    }
    active_count_ = alive;
    last_deflected_ = deflected;
    last_gpu_hits_ = cpu_hits;

    if (readback_gpu_hits && device.has_webgpu_device()) {
        if (auto rb = device.readback_buffer(hit_stats_buf_, 0, 8); rb && rb->size() >= 8) {
            uint32_t gpu_vals[2]{0, 0};
            std::memcpy(gpu_vals, rb->data(), 8);
            last_gpu_hits_ = gpu_vals[0];
            last_deflected_ = gpu_vals[1];
        }
    }
    return last_gpu_hits_;
}

} // namespace moonlite::render
