#pragma once

#include "moonlite/core/math.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/rhi/render_graph.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::render {

struct PointLight {
    Vec3 position{0.0f, 3.0f, 0.0f};
    float radius{10.0f};
    Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity{1.0f};
};

struct CameraState {
    Vec3 position{0.0f, 2.0f, 6.0f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    float fov_y_rad{1.04719755f};
    float aspect{16.0f / 9.0f};
    float z_near{0.1f};
    float z_far{500.0f};
};

struct RenderFrameStats {
    uint32_t visible_instances{0};
    uint32_t culled_instances{0};
    uint32_t active_lights{0};
    uint32_t csm_cascades{3};
    bool gtao_enabled{true};
    bool bloom_enabled{true};
    uint32_t executed_passes{0};
    uint32_t culled_passes{0};
    bool gpu_executed{false};
};

// Clustered Forward+ + GPU-Driven Render Pipeline (engine_design.md §3.1 - §3.3)
// Backed by Slang -> WGSL shaders and real WebGPU compute/render execution.
class ForwardPlusRenderer {
public:
    VoidResult initialize(rhi::RhiDevice& device, bool render_to_surface = false) noexcept;

    void build_and_render(rhi::RhiDevice& device,
                          rhi::RenderGraph& graph,
                          EcsWorld& world,
                          const TransformSystem& transforms,
                          const CameraState& camera,
                          std::span<const PointLight> lights,
                          uint32_t width,
                          uint32_t height) noexcept;

    const RenderFrameStats& last_stats() const noexcept { return last_stats_; }
    const std::vector<rhi::DrawIndexedIndirectCommand>& indirect_commands() const noexcept {
        return indirect_cmds_;
    }

    rhi::RhiBufferHandle indirect_gpu_buffer() const noexcept { return indirect_buf_; }
    rhi::RhiBufferHandle cluster_grid_gpu_buffer() const noexcept { return cluster_grid_buf_; }
    rhi::RhiTextureHandle offscreen_color_target() const noexcept { return offscreen_color_; }

private:
    void ensure_render_targets(rhi::RhiDevice& device, uint32_t width, uint32_t height) noexcept;

    static constexpr uint32_t kMaxInstances = 2048;
    static constexpr uint32_t kMaxLights = 256;
    static constexpr uint32_t kTotalClusters = 16 * 9 * 24; // 3456

    bool render_to_surface_{false};
    uint32_t rt_width_{0};
    uint32_t rt_height_{0};

    rhi::RhiBufferHandle cube_vb_{};
    rhi::RhiBufferHandle cube_ib_{};
    rhi::RhiBufferHandle frame_ubo_{};
    rhi::RhiBufferHandle cull_ubo_{};
    rhi::RhiBufferHandle cluster_ubo_{};
    rhi::RhiBufferHandle gpu_instance_buf_{};
    rhi::RhiBufferHandle visible_indices_buf_{};
    rhi::RhiBufferHandle indirect_buf_{};
    rhi::RhiBufferHandle lights_buf_{};
    rhi::RhiBufferHandle cluster_grid_buf_{};

    rhi::RhiTextureHandle offscreen_color_{};
    rhi::RhiTextureHandle depth_tex_{};

    rhi::RhiBindGroupLayoutHandle cull_bgl_{};
    rhi::RhiBindGroupLayoutHandle cluster_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g0_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g1_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g2_bgl_{};

    rhi::RhiBindGroupHandle cull_bg_{};
    rhi::RhiBindGroupHandle cluster_bg_{};
    rhi::RhiBindGroupHandle fwd_g0_bg_{};
    rhi::RhiBindGroupHandle fwd_g1_bg_{};
    rhi::RhiBindGroupHandle fwd_g2_bg_{};

    rhi::RhiPipelineHandle cull_pipe_{};
    rhi::RhiPipelineHandle cluster_light_pipe_{};
    rhi::RhiPipelineHandle pbr_forward_pipe_{};

    std::vector<rhi::DrawIndexedIndirectCommand> indirect_cmds_;
    RenderFrameStats last_stats_{};
};

} // namespace moonlite::render
