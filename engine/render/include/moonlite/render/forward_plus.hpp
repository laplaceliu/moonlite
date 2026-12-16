#pragma once

#include "moonlite/core/math.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/render/font_atlas.hpp"
#include "moonlite/render/gpu_compute_systems.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/rhi/render_graph.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::render {

enum class RenderDebugView : uint8_t {
    Final = 0,
    Albedo = 1,
    Normal = 2,
    Roughness = 3,
    LightingOnly = 4,
    Wireframe = 5,
};

inline const char* debug_view_name(RenderDebugView v) noexcept {
    switch (v) {
        case RenderDebugView::Final: return "FINAL";
        case RenderDebugView::Albedo: return "ALBEDO";
        case RenderDebugView::Normal: return "NORMAL";
        case RenderDebugView::Roughness: return "ROUGHNESS";
        case RenderDebugView::LightingOnly: return "LIGHTING";
        case RenderDebugView::Wireframe: return "WIREFRAME";
    }
    return "FINAL";
}

struct SceneFxState {
    Vec3 dir_light_dir{0.577f, 0.577f, 0.577f};
    Vec3 dir_light_color{1.0f, 0.96f, 0.90f};
    float dir_light_intensity{3.0f};
    float ibl_strength{0.75f};
    float ssr_strength{0.0f};
    float bloom_intensity{0.45f};
    float exposure{1.15f};
    float chromatic_aberration{0.0f};
    float shockwave_uv[2]{0.5f, 0.5f};
    float shockwave_radius{0.0f};
    float shockwave_strength{0.0f};
    float time_sec{0.0f};
    float clear_rgba[4]{0.04f, 0.06f, 0.10f, 1.0f};
    RenderDebugView debug_view{RenderDebugView::Final};
    bool skybox_enabled{false};
    bool fxaa_enabled{true};
    bool taa_enabled{false};
    float taa_blend{0.15f};
};

struct PointLight {
    Vec3 position{0.0f, 3.0f, 0.0f};
    float radius{10.0f};
    Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity{1.0f};
    // Spot extension: outer_cone_cos > 0 enables a cone; <= 0 behaves as an omnidirectional point light.
    Vec3 direction{0.0f, -1.0f, 0.0f};
    float inner_cone_cos{0.0f};
    float outer_cone_cos{0.0f};
    bool cast_shadow{false};
};

struct CameraState {
    Vec3 position{0.0f, 2.0f, 6.0f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    float fov_y_rad{1.04719755f};
    float aspect{16.0f / 9.0f};
    float z_near{0.1f};
    float z_far{500.0f};
};

struct MaterialDesc {
    float base_color[4]{0.82f, 0.35f, 0.22f, 1.0f};
    float roughness{0.35f};
    float metallic{0.25f};
    float ao{1.0f};
    uint32_t albedo_tex_id{0};               // 0 => procedural / no texture override
    uint32_t normal_tex_id{0};               // tangent-space normal map (RGBA8)
    uint32_t metallic_roughness_tex_id{0};   // glTF metallicRoughness: G=roughness, B=metallic
    uint32_t ao_tex_id{0};                   // AO map: R channel
    float normal_scale{1.0f};
};

struct UiQuadCmd {
    float x{0.0f}, y{0.0f}, w{32.0f}, h{32.0f};
    float u0{0.0f}, v0{0.0f}, u1{1.0f}, v1{1.0f};
    float rgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
    // 0 = solid color rect, 1 = MSDF built-in ASCII atlas, 2 = RGBA/alpha TTF font atlas.
    uint8_t text_mode{0};
};

struct EditorGizmoState {
    bool enabled{false};
    bool grid_enabled{true};
    bool outline_enabled{true};
    bool has_selection{false};
    uint8_t mode{0};        // 0=Translate, 1=Rotate, 2=Scale
    uint8_t active_axis{0}; // 0=None, 1=X, 2=Y, 3=Z
    uint32_t selected_entity_bits{0};
    Vec3 selected_origin{0.0f, 0.0f, 0.0f};
    Vec3 selected_scale{1.0f, 1.0f, 1.0f};
};

struct RenderFrameStats {
    uint32_t visible_instances{0};
    uint32_t culled_instances{0};
    uint32_t transparent_instances{0};
    uint32_t active_lights{0};
    uint32_t shadowed_lights{0};
    uint32_t csm_cascades{3};
    uint32_t scaled_width{0};
    uint32_t scaled_height{0};
    uint32_t output_width{0};
    uint32_t output_height{0};
    bool gtao_enabled{true};
    bool bloom_enabled{true};
    bool fxaa_enabled{false};
    bool taa_enabled{false};
    bool hiz_enabled{false};
    uint32_t executed_passes{0};
    uint32_t culled_passes{0};
    uint32_t ui_quads_drawn{0};
    bool gpu_executed{false};
};

// Clustered Forward+ + GPU-Driven Render Pipeline (engine_design.md §3.1 - §3.3)
// Full Slang -> WGSL pipeline:
//   Depth Pre-Pass -> Hi-Z Downsample -> Multi-Workgroup-Safe GPU Frustum/Occlusion Cull ->
//   Cluster Light Culling -> 4-Cascade CSM Shadow Atlas -> PBR + Prefiltered IBL + BRDF LUT ->
//   GPU Compute Particles / Swarm / Bullet-Hell -> SSR + GTAO + Bloom + Distortion + ACES ->
//   MSDF 2D UI Overlay + Object-ID GPU Picking.
class ForwardPlusRenderer {
public:
    using HdrOverlayCallback = std::function<void(rhi::RhiDevice&,
                                                  rhi::RhiTextureHandle hdr_color,
                                                  rhi::RhiTextureHandle depth_tex,
                                                  const Mat4& view_proj,
                                                  const Vec3& cam_right,
                                                  const Vec3& cam_up)>;
    // Optional fullscreen HDR background pass (procedural sky / nebula). Invoked before opaque geometry
    // clears & fills the HDR target; returning true tells the PBR pass the target was already cleared.
    using HdrBackgroundCallback = std::function<bool(rhi::RhiDevice&,
                                                     rhi::RhiTextureHandle hdr_color,
                                                     uint32_t width,
                                                     uint32_t height)>;

    VoidResult initialize(rhi::RhiDevice& device, bool render_to_surface = false) noexcept;

    // Replaces the built-in ASCII MSDF UI font with a TrueType/OpenType atlas (including CJK
    // glyphs rasterized on demand from the provided font file).
    bool load_ui_font_ttf(rhi::RhiDevice& device, std::span<const std::byte> ttf_bytes,
                          float pixel_height = 16.0f, uint32_t atlas_w = 512,
                          uint32_t atlas_h = 512) noexcept;
    // Loads the first available OS font (prefers a CJK-capable font on native desktop).
    bool load_ui_font_system(rhi::RhiDevice& device, float pixel_height = 16.0f) noexcept;
    bool ui_font_loaded() const noexcept { return ui_font_ttf_active_; }
    const FontAtlas* ui_font_atlas() const noexcept {
        return ui_font_ttf_active_ ? &ui_font_atlas_ : nullptr;
    }
    // Pixel width of `text` (widest line) using the active UI font. Rasterizes missing glyphs
    // on demand; returns 0 when no TrueType font is loaded so callers can fall back to an estimate.
    float measure_ui_text(std::string_view text, float scale = 1.0f) noexcept;

    uint32_t register_mesh(rhi::RhiDevice& device, const MeshAsset& mesh) noexcept;
    uint32_t register_ktx2_texture(rhi::RhiDevice& device, const Ktx2Texture& ktx) noexcept;
    void set_material(uint32_t material_id, const MaterialDesc& mat) noexcept;
    // Binds all four PBR texture slots (albedo/normal/metallic-roughness/AO) for one material.
    bool configure_material_textures(rhi::RhiDevice& device, uint32_t material_id,
                                     uint32_t albedo_tex_id, uint32_t normal_tex_id,
                                     uint32_t metallic_roughness_tex_id, uint32_t ao_tex_id) noexcept;
    MaterialDesc material_desc(uint32_t material_id) const noexcept {
        return (material_id < materials_.size()) ? materials_[material_id] : MaterialDesc{};
    }
    size_t material_count() const noexcept { return materials_.size(); }
    size_t texture_count() const noexcept { return textures_.size(); }
    void set_bone_matrices(std::span<const Mat4> bones) noexcept;
    void set_scene_fx(const SceneFxState& fx) noexcept { scene_fx_ = fx; }
    const SceneFxState& scene_fx() const noexcept { return scene_fx_; }
    void set_editor_gizmo_state(const EditorGizmoState& state) noexcept { editor_gizmo_ = state; }
    const EditorGizmoState& editor_gizmo_state() const noexcept { return editor_gizmo_; }
    // Registers a TaskGraph task that completes once all async-created pipelines are ready.
    TaskId register_pipeline_prewarm(TaskGraph& tg, rhi::RhiDevice& device) noexcept;
    void set_hdr_overlay_callback(HdrOverlayCallback cb) noexcept { hdr_overlay_cb_ = std::move(cb); }
    void set_hdr_background_callback(HdrBackgroundCallback cb) noexcept { hdr_background_cb_ = std::move(cb); }
    // When disabled, primary-mesh instances are drawn directly in CPU submission order instead of
    // routing through the GPU frustum/Hi-Z cull compute pass. Useful for small scenes and as a
    // fallback on drivers where indirect draw / compute culling misbehaves.
    void set_gpu_culling_enabled(bool enabled) noexcept { gpu_culling_enabled_ = enabled; }
    bool gpu_culling_enabled() const noexcept { return gpu_culling_enabled_; }

    // ---- Shader hot reload (M1-c) ----
    // Replaces the WGSL used by every pipeline that consumes the shader `stem` (e.g. "pbr_forward")
    // and rebuilds those pipelines in place. Unknown stems and empty sources return false; a source
    // that fails to compile rolls back to the previous one so the renderer cannot be wedged.
    bool reload_shader(rhi::RhiDevice& device, std::string_view stem, std::string_view wgsl) noexcept;
    bool has_shader_override(std::string_view stem) const noexcept;
    size_t shader_override_count() const noexcept { return shader_overrides_.size(); }
    void clear_shader_overrides() noexcept { shader_overrides_.clear(); }

    GpuParticleSystem& particles() noexcept { return particles_; }
    GpuSwarmSystem& swarm() noexcept { return swarm_; }
    GpuBulletSystem& bullets() noexcept { return bullets_; }

    void queue_ui_rect(float x, float y, float w, float h, float r, float g, float b, float a) noexcept;
    void queue_ui_text(float x, float y, float scale, std::string_view text, float r, float g, float b, float a) noexcept;

    uint32_t flush_uploads(rhi::RhiDevice& device, double budget_ms = 2.0) noexcept {
        return upload_queue_.flush_budget(device, budget_ms);
    }
    size_t pending_uploads() const noexcept { return upload_queue_.pending_count(); }

    void build_and_render(rhi::RhiDevice& device,
                          rhi::RenderGraph& graph,
                          EcsWorld& world,
                          const TransformSystem& transforms,
                          const CameraState& camera,
                          std::span<const PointLight> lights,
                          uint32_t width,
                          uint32_t height) noexcept;

    // GPU Object-ID picking pass returning EntityId at pixel (px, py)
    EntityId pick_entity_at(rhi::RhiDevice& device, uint32_t px, uint32_t py) noexcept;
    // GPU Object-ID rectangle picking (R32Uint region readback, deduplicated in row-major order)
    std::vector<EntityId> pick_entities_rect(rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                             uint32_t width, uint32_t height) noexcept;

    const RenderFrameStats& last_stats() const noexcept { return last_stats_; }
    const std::vector<rhi::DrawIndexedIndirectCommand>& indirect_commands() const noexcept {
        return indirect_cmds_;
    }

    rhi::RhiBufferHandle indirect_gpu_buffer() const noexcept { return indirect_buf_; }
    rhi::RhiBufferHandle cluster_grid_gpu_buffer() const noexcept { return cluster_grid_buf_; }
    rhi::RhiTextureHandle offscreen_color_target() const noexcept { return offscreen_color_; }
    rhi::RhiTextureHandle hdr_color_target() const noexcept { return hdr_color_; }
    rhi::RhiTextureHandle depth_target() const noexcept { return depth_tex_; }
    rhi::RhiTextureHandle shadow_atlas_target() const noexcept { return shadow_atlas_; }

private:
    struct MeshSlot {
        rhi::RhiBufferHandle vb{};
        rhi::RhiBufferHandle ib{};
        std::vector<MeshLod> lods;
        float bound_radius{1.0f};
        bool ready{false};
    };

    struct TexSlot {
        rhi::RhiTextureHandle tex{};
        rhi::RhiBindGroupHandle mat_bg{};
        uint32_t mips_uploaded{0};
        uint32_t total_mips{0};
    };

    struct CustomBucket {
        uint32_t mesh_id{0};
        uint32_t material_id{0};
        uint32_t first_instance{0};
        uint32_t instance_count{0};
        uint32_t index_count{0};
    };

    // Creates (or re-creates) every render pipeline from the embedded WGSL, honouring shader overrides.
    void submit_pick_pass(rhi::RhiDevice& device) noexcept;
    VoidResult create_pipelines(rhi::RhiDevice& device) noexcept;
    bool pipelines_ready(rhi::RhiDevice& device) const noexcept;
    std::string shader_source(std::string_view stem, const char* fallback) const;

    void ensure_render_targets(rhi::RhiDevice& device,
                               uint32_t out_w,
                               uint32_t out_h,
                               uint32_t scene_w,
                               uint32_t scene_h) noexcept;
    void rebuild_surface_pipelines(rhi::RhiDevice& device, rhi::TextureFormat format) noexcept;

    static constexpr uint32_t kMaxInstances = 2048;
    static constexpr uint32_t kMaxLights = 256;
    static constexpr uint32_t kMaxSpotShadows = 8;
    static constexpr uint32_t kSpotShadowAtlasSize = 1024; // 4x4 grid of 256x256 spot shadow tiles
    static constexpr uint32_t kSpotShadowTileSize = 256;
    static constexpr uint32_t kMaxBones = 256;
    static constexpr uint32_t kTotalClusters = 16 * 9 * 24; // 3456
    static constexpr uint32_t kShadowAtlasSize = 1024;     // 2x2 grid of 512x512 cascades
    static constexpr uint32_t kShadowTileSize = 512;

    bool render_to_surface_{false};
    rhi::TextureFormat surface_color_format_{rhi::TextureFormat::BGRA8Unorm};
    uint32_t out_width_{0};
    uint32_t out_height_{0};
    uint32_t scene_width_{0};
    uint32_t scene_height_{0};
    uint32_t hiz_width_{0};
    uint32_t hiz_height_{0};
    bool hiz_valid_{false};

    // Core GPU buffers (dynamic buffers set retain_cpu_copy=false to avoid duplicate CPU RAM)
    rhi::RhiBufferHandle cube_vb_{};
    rhi::RhiBufferHandle cube_ib_{};
    rhi::RhiBufferHandle frame_ubo_{};
    rhi::RhiBufferHandle mat_ubo_{};
    rhi::RhiBufferHandle cull_ubo_{};
    rhi::RhiBufferHandle cluster_ubo_{};
    rhi::RhiBufferHandle depth_pass_ubo_{};
    rhi::RhiBufferHandle shadow_pass_ubos_[4]{};
    rhi::RhiBufferHandle spot_pass_ubos_[kMaxSpotShadows]{};
    rhi::RhiTextureHandle spot_shadow_atlas_{};
    rhi::RhiBufferHandle hiz_ubo_{};
    rhi::RhiBufferHandle post_fx_ubo_{};
    rhi::RhiBufferHandle ui_ubo_{};
    rhi::RhiBufferHandle ui_vb_{};
    rhi::RhiBufferHandle ui_ib_{};

    rhi::RhiBufferHandle gpu_instance_buf_{};
    rhi::RhiBufferHandle instance_entity_id_buf_{};
    rhi::RhiBufferHandle visible_indices_buf_{};
    rhi::RhiBufferHandle indirect_buf_{};
    rhi::RhiBufferHandle lights_buf_{};
    rhi::RhiBufferHandle cluster_grid_buf_{};
    rhi::RhiBufferHandle bone_matrices_buf_{};
    rhi::RhiBufferHandle hiz_buf_{};

    // Render targets & default IBL / Shadow / MSDF textures
    rhi::RhiTextureHandle offscreen_color_{};
    rhi::RhiTextureHandle hdr_color_{};
    rhi::RhiTextureHandle taa_history_tex_{};
    bool taa_history_valid_{false};
    rhi::RhiTextureHandle depth_tex_{};
    rhi::RhiTextureHandle shadow_atlas_{};
    rhi::RhiTextureHandle pick_tex_{};
    rhi::RhiTextureHandle ibl_env_tex_{};
    rhi::RhiTextureHandle brdf_lut_tex_{};
    rhi::RhiTextureHandle default_white_tex_{};
    rhi::RhiTextureHandle msdf_atlas_tex_{};

    rhi::RhiSamplerHandle linear_sampler_{};
    rhi::RhiSamplerHandle clamp_sampler_{};
    rhi::RhiSamplerHandle shadow_sampler_{};

    // Bind group layouts & bind groups (aligned to maxBindGroups = 4)
    rhi::RhiBindGroupLayoutHandle cull_bgl_{};
    rhi::RhiBindGroupLayoutHandle cluster_bgl_{};
    rhi::RhiBindGroupLayoutHandle depth_g0_bgl_{};
    rhi::RhiBindGroupLayoutHandle depth_g1_bgl_{};
    rhi::RhiBindGroupLayoutHandle hiz_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g0_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g1_bgl_{};
    rhi::RhiBindGroupLayoutHandle fwd_g2_bgl_{};
    rhi::RhiBindGroupLayoutHandle post_fx_bgl_{};
    rhi::RhiBindGroupLayoutHandle ui_bgl_{};
    rhi::RhiBindGroupLayoutHandle pick_g1_bgl_{};

    rhi::RhiBindGroupHandle cull_bg_{};
    rhi::RhiBindGroupHandle cluster_bg_{};
    rhi::RhiBindGroupHandle depth_g0_bg_{};
    rhi::RhiBindGroupHandle depth_g1_bg_{};
    rhi::RhiBindGroupHandle shadow_g0_bgs_[4]{};
    rhi::RhiBindGroupHandle spot_g0_bgs_[kMaxSpotShadows]{};
    rhi::RhiBindGroupHandle hiz_bg_{};
    rhi::RhiBindGroupHandle fwd_g0_bg_{};
    rhi::RhiBindGroupHandle fwd_g1_default_bg_{};
    std::vector<rhi::RhiBindGroupHandle> material_bgs_;
    rhi::RhiBindGroupHandle fwd_g2_bg_{};
    rhi::RhiBindGroupHandle post_fx_bg_{};
    rhi::RhiBindGroupHandle ui_bg_{};
    rhi::RhiBindGroupHandle pick_g1_bg_{};
    rhi::RhiBufferHandle editor_gizmo_ubo_{};
    rhi::RhiBindGroupLayoutHandle editor_gizmo_bgl_{};
    rhi::RhiBindGroupHandle editor_gizmo_bg_{};

    // WebGL2 fallback data textures (replacing SSBOs on GLES 3.00)
    rhi::RhiTextureHandle gl2_instance_tex_{};
    rhi::RhiTextureHandle gl2_visible_tex_{};
    rhi::RhiTextureHandle gl2_entity_id_tex_{};
    rhi::RhiTextureHandle gl2_bone_tex_{};
    rhi::RhiBindGroupLayoutHandle gl2_fwd_g2_bgl_{};
    rhi::RhiBindGroupHandle gl2_fwd_g2_bg_{};
    rhi::RhiBindGroupLayoutHandle gl2_pick_g1_bgl_{};
    rhi::RhiBindGroupHandle gl2_pick_g1_bg_{};

    // Pipelines
    rhi::RhiPipelineHandle cull_pipe_{};
    rhi::RhiPipelineHandle cluster_light_pipe_{};
    rhi::RhiPipelineHandle depth_prepass_pipe_{};
    rhi::RhiPipelineHandle shadow_depth_pipe_{};
    rhi::RhiPipelineHandle hiz_pipe_{};
    rhi::RhiPipelineHandle pbr_forward_pipe_{};
    rhi::RhiPipelineHandle pbr_forward_lite_pipe_{};
    rhi::RhiPipelineHandle pbr_transparent_pipe_{};
    rhi::RhiPipelineHandle pbr_transparent_lite_pipe_{};
    rhi::RhiPipelineHandle skybox_pipe_{};
    rhi::RhiPipelineHandle post_fx_pipe_{};
    rhi::RhiPipelineHandle post_fx_lite_pipe_{};
    rhi::RhiPipelineHandle ui_overlay_pipe_{};
    rhi::RhiPipelineHandle pick_pipe_{};
    rhi::RhiPipelineHandle editor_gizmo_pipe_{};

    // Registered meshes, KTX2 textures, materials & upload queue
    std::vector<MeshSlot> meshes_;
    std::vector<TexSlot> textures_;
    std::vector<MaterialDesc> materials_;
    rhi::RhiUploadQueue upload_queue_;

    // Preallocated scratch vectors (zero per-frame heap allocations)
    struct GpuInstanceInput {
        Mat4 world_matrix{Mat4::identity()};
        float bounding_sphere[4]{0.0f, 0.0f, 0.0f, 1.0f};
        float color_roughness[4]{0.0f, 0.0f, 0.0f, -1.0f}; // a <= 0 => fallback to uMat
        float emissive_metal[4]{0.0f, 0.0f, 0.0f, -1.0f};  // a < 0  => fallback to uMat
        float extra_params[4]{1.0f, 0.0f, 0.0f, 0.0f};     // x = alpha, y = boneIndex
    };
    struct TransparentBucket {
        uint32_t mesh_id{0};
        uint32_t material_id{0};
        uint32_t instance_idx{0};
        uint32_t index_count{0};
        float dist_sq{0.0f};
    };
    struct GpuPointLight {
        float pos_radius[4]{0.0f, 0.0f, 0.0f, 1.0f};
        float color_int[4]{1.0f, 1.0f, 1.0f, 1.0f};
        float direction_cone[4]{0.0f, -1.0f, 0.0f, 0.0f}; // xyz = view-space dir, w = outer cone cos
        float cone_params[4]{0.0f, 0.0f, 0.0f, 0.0f};     // x=inner cos, y=castShadow, z=shadow slot
    };
    struct UiVertex {
        float pos[2];
        float is_msdf;
        float uv[2];
        float color[4];
    };

    struct OpaqueSortItem {
        float depth_sq{0.0f};
        uint32_t index{0};
    };
    std::vector<GpuInstanceInput> scratch_instances_;
    std::vector<uint32_t> scratch_entity_ids_;
    std::vector<uint32_t> scratch_mesh_ids_;
    std::vector<uint32_t> scratch_mat_ids_;
    std::vector<OpaqueSortItem> scratch_opaque_sort_;
    std::vector<uint32_t> scratch_visible_order_;
    std::vector<float> scratch_gl2_visible_floats_;
    std::vector<float> scratch_gl2_entity_floats_;
    std::vector<GpuPointLight> scratch_lights_;
    std::vector<UiQuadCmd> queued_ui_quads_;
    std::vector<UiVertex> scratch_ui_verts_;
    std::vector<uint32_t> scratch_ui_indices_;
    std::vector<rhi::DrawIndexedIndirectCommand> indirect_cmds_;
    std::vector<CustomBucket> scratch_custom_buckets_;
    std::vector<TransparentBucket> scratch_transparent_buckets_;

    GpuParticleSystem particles_;
    GpuSwarmSystem swarm_;
    GpuBulletSystem bullets_;
    SceneFxState scene_fx_{};
    EditorGizmoState editor_gizmo_{};
    HdrOverlayCallback hdr_overlay_cb_{};
    HdrBackgroundCallback hdr_background_cb_{};
    bool gpu_culling_enabled_{true};

    uint32_t last_primary_mesh_id_{0};
    uint32_t last_inst_count_{0};
    uint32_t last_visible_opaque_count_{0};
    uint32_t last_device_gen_{0};
    Mat4 last_view_proj_{Mat4::identity()};
    std::vector<Mat4> pending_bones_;
    bool bones_dirty_{false};
    // Hot-reloaded WGSL overrides keyed by shader stem (see reload_shader)
    std::unordered_map<std::string, std::string> shader_overrides_;
    FontAtlas ui_font_atlas_{};
    bool ui_font_ttf_active_{false};
    bool ui_font_atlas_dirty_{false};
    float ui_font_pixel_height_{16.0f};
    RenderFrameStats last_stats_{};
};

} // namespace moonlite::render
