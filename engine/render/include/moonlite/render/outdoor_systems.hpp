#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace moonlite::render {

struct OutdoorSunState {
    Vec3 sun_dir{0.4f, 0.85f, 0.34f};
    Vec3 sun_color{1.0f, 0.96f, 0.88f};
    float sun_intensity{3.2f};
    Vec3 fog_color{0.56f, 0.76f, 0.96f};
};

struct OutdoorEnvironment {
    float time_of_day{11.5f};       // 0..24h (6=Dawn, 12=Noon, 17.2=Golden Hour, 18.4=Sunset, 22=Night)
    Vec2 wind_dir{0.85f, 0.52f};
    float wind_strength{1.0f};      // 0.2..4.0
    float water_level{0.0f};
    float cloud_base_alt{78.0f};
    float cloud_top_alt{158.0f};
    float cloud_coverage{0.52f};
    float fog_density{0.0014f};
    bool freeze_culling_camera{false};

    static OutdoorSunState compute_sun_state(float time_of_day) noexcept;
};

struct OutdoorRenderStats {
    uint32_t terrain_patches_visible{0};
    uint32_t terrain_patches_culled{0};
    uint32_t terrain_triangles{0};
    uint32_t foliage_total_tufts{0};
    uint32_t foliage_estimated_visible{0};
    float foliage_culled_percent{0.0f};
    uint32_t total_triangles{0};
    uint32_t draw_calls{0};
    double cloud_pass_ms{0.0};
    bool gpu_executed{false};
};

// Reusable Open-World Outdoor WebGPU Renderer:
// - CDLOD Continuous-LOD Terrain with vertex morphing (zero popping)
// - GPU-Driven Foliage Frustum + Distance-LOD Culling (Compute -> DrawIndexedIndirect)
// - Gerstner Wave Ocean & Shallow Lagoon Water (depth absorption, caustics, shore foam, glider wake)
// - Physical Sky (Rayleigh/Mie) + 3D Volumetric Clouds Raymarching + God Rays
// - GPU Verlet Cloth Simulation (traveler cape/scarf)
class OutdoorWorldRenderer {
public:
    static constexpr uint32_t kHeightmapDim = 256;
    static constexpr float kWorldSize = 1024.0f;
    static constexpr uint32_t kPatchGridRes = 16;
    static constexpr uint32_t kMaxTerrainPatches = 256;
    static constexpr uint32_t kClothCols = 6;
    static constexpr uint32_t kClothRows = 16;

    VoidResult initialize(rhi::RhiDevice& device, uint32_t foliage_tuft_count = 65536) noexcept;

    // Procedurally generate the Windborne Isle 4-zone open-world heightmap & meadow foliage distribution
    void generate_island_heightmap(rhi::RhiDevice& device) noexcept;

    float sample_height(float x, float z) const noexcept;
    Vec3 sample_normal(float x, float z) const noexcept;

    // Record a low-altitude glider water-skim wake ripple
    void add_water_wake(float x, float z, float intensity = 1.0f) noexcept;

    // Reset Verlet cloth nodes to traveler's shoulders (call on teleport / init)
    void reset_cloth(rhi::RhiDevice& device, const Vec3& left_shoulder, const Vec3& right_shoulder) noexcept;

    // Update CDLOD selection, wake ages, and dispatch GPU foliage culling + cloth simulation compute passes
    void update_and_dispatch(rhi::RhiDevice& device,
                             float dt,
                             float time_sec,
                             const OutdoorEnvironment& env,
                             const CameraState& render_cam,
                             const Vec3& player_pos,
                             const Vec3& player_vel,
                             const Vec3& shoulder_l,
                             const Vec3& shoulder_r) noexcept;

    // Render CDLOD Terrain -> Indirect Grass Foliage -> Verlet Cloth -> Gerstner Water -> Volumetric Clouds/Sky
    void render_hdr(rhi::RhiDevice& device,
                    rhi::RhiTextureHandle hdr_color,
                    rhi::RhiTextureHandle depth_tex,
                    uint32_t width,
                    uint32_t height,
                    const OutdoorEnvironment& env,
                    const CameraState& render_cam,
                    float time_sec) noexcept;

    const OutdoorRenderStats& stats() const noexcept { return stats_; }
    bool is_initialized() const noexcept { return initialized_; }

private:
    struct WakePoint {
        float x{0.0f};
        float z{0.0f};
        float age{-1.0f}; // <0 inactive
        float intensity{0.0f};
    };

    struct TerrainPatchGpu {
        float origin_size_morph[4]{0.0f, 0.0f, 64.0f, 0.0f};
        float lod_info[4]{0.0f, 0.0f, 0.0f, 0.0f};
    };

    void select_cdlod_patches(const CameraState& cull_cam, const float frustum_planes[6][4]) noexcept;
    void select_cdlod_node(float x, float z, float size, uint32_t lod,
                           const Vec3& cam_pos, const float frustum_planes[6][4]) noexcept;

    bool initialized_{false};
    bool software_mode_{false};
    uint32_t foliage_count_{0};
    uint32_t foliage_index_count_{0};
    uint32_t terrain_index_count_{0};
    uint32_t water_index_count_{0};

    std::vector<float> heightmap_; // kHeightmapDim * kHeightmapDim
    std::vector<TerrainPatchGpu> visible_patches_;
    std::array<WakePoint, 8> wake_ring_{};
    uint32_t wake_cursor_{0};

    bool has_frozen_cam_{false};
    CameraState frozen_cam_{};

    // GPU Buffers
    rhi::RhiBufferHandle heightmap_buf_{};
    rhi::RhiBufferHandle terrain_vb_{};
    rhi::RhiBufferHandle terrain_ib_{};
    rhi::RhiBufferHandle terrain_ubo_{};
    rhi::RhiBufferHandle terrain_patches_buf_{};

    rhi::RhiBufferHandle water_vb_{};
    rhi::RhiBufferHandle water_ib_{};
    rhi::RhiBufferHandle water_ubo_{};

    rhi::RhiBufferHandle foliage_vb_{};
    rhi::RhiBufferHandle foliage_ib_{};
    rhi::RhiBufferHandle foliage_cull_ubo_{};
    rhi::RhiBufferHandle foliage_render_ubo_{};
    rhi::RhiBufferHandle foliage_all_buf_{};
    rhi::RhiBufferHandle foliage_visible_buf_{};
    rhi::RhiBufferHandle foliage_indirect_buf_{};

    rhi::RhiBufferHandle atmo_ubo_{};

    rhi::RhiBufferHandle cloth_sim_ubo_{};
    rhi::RhiBufferHandle cloth_render_ubo_{};
    rhi::RhiBufferHandle cloth_nodes_buf_{};

    // Bind Group Layouts & Bind Groups
    rhi::RhiBindGroupLayoutHandle terrain_bgl_{};
    rhi::RhiBindGroupHandle terrain_bg_{};

    rhi::RhiBindGroupLayoutHandle water_bgl_{};
    rhi::RhiBindGroupHandle water_bg_{};

    rhi::RhiBindGroupLayoutHandle foliage_cull_bgl_{};
    rhi::RhiBindGroupHandle foliage_cull_bg_{};
    rhi::RhiBindGroupLayoutHandle foliage_render_bgl_{};
    rhi::RhiBindGroupHandle foliage_render_bg_{};

    rhi::RhiBindGroupLayoutHandle atmo_bgl_{};
    rhi::RhiBindGroupHandle atmo_bg_{};
    rhi::RhiTextureHandle cached_depth_tex_{};

    rhi::RhiBindGroupLayoutHandle cloth_sim_bgl_{};
    rhi::RhiBindGroupHandle cloth_sim_bg_{};
    rhi::RhiBindGroupLayoutHandle cloth_render_bgl_{};
    rhi::RhiBindGroupHandle cloth_render_bg_{};

    // Pipelines
    rhi::RhiPipelineHandle terrain_pipe_{};
    rhi::RhiPipelineHandle terrain_lite_pipe_{};
    rhi::RhiPipelineHandle water_pipe_{};
    rhi::RhiPipelineHandle water_lite_pipe_{};
    rhi::RhiPipelineHandle foliage_cull_pipe_{};
    rhi::RhiPipelineHandle foliage_render_pipe_{};
    rhi::RhiPipelineHandle atmo_pipe_{};
    rhi::RhiPipelineHandle cloth_sim_pipe_{};
    rhi::RhiPipelineHandle cloth_render_pipe_{};

    OutdoorRenderStats stats_{};
};

} // namespace moonlite::render
