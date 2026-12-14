#include "moonlite/render/forward_plus.hpp"
#include "moonlite/render/generated_shaders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace moonlite::render {

namespace {

struct alignas(16) GpuCullUniforms {
    float frustum_planes[6][4]{};
    uint32_t instance_count{0};
    uint32_t index_count{36};
    uint32_t pad0{0};
    uint32_t pad1{0};
};
static_assert(sizeof(GpuCullUniforms) == 112);

struct alignas(16) GpuInstanceInput {
    Mat4 world_matrix{Mat4::identity()};
    float bounding_sphere[4]{0.0f, 0.0f, 0.0f, 1.0f};
};
static_assert(sizeof(GpuInstanceInput) == 80);

struct alignas(16) GpuClusterConfig {
    Mat4 inv_proj{Mat4::identity()};
    uint32_t grid_dim[4]{16, 9, 24, 0};
    float z_near{0.1f};
    float z_far{500.0f};
    float pad0{0.0f};
    float pad1{0.0f};
};
static_assert(sizeof(GpuClusterConfig) == 96);

struct alignas(16) GpuPointLight {
    float pos_radius[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float color_int[4]{1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(GpuPointLight) == 32);

struct alignas(16) GpuFrameGlobals {
    Mat4 view_proj{Mat4::identity()};
    Mat4 view_mat{Mat4::identity()};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float light_dir_int[4]{0.577f, 0.577f, 0.577f, 3.0f};
    float light_color[4]{1.0f, 0.96f, 0.90f, 0.65f};
    float base_color_rough[4]{0.82f, 0.35f, 0.22f, 0.35f};
    float metallic_spec[4]{0.25f, 1.0f, 1.1f, 0.1f};
    uint32_t screen_cluster[4]{1280, 720, 50000, 1};
};
static_assert(sizeof(GpuFrameGlobals) == 224);

struct CubeVertex {
    float pos[3];
    float normal[3];
};

constexpr CubeVertex kCubeVerts[24] = {
    // +Z
    {{-0.5f,-0.5f, 0.5f},{0,0,1}}, {{ 0.5f,-0.5f, 0.5f},{0,0,1}}, {{ 0.5f, 0.5f, 0.5f},{0,0,1}}, {{-0.5f, 0.5f, 0.5f},{0,0,1}},
    // -Z
    {{ 0.5f,-0.5f,-0.5f},{0,0,-1}}, {{-0.5f,-0.5f,-0.5f},{0,0,-1}}, {{-0.5f, 0.5f,-0.5f},{0,0,-1}}, {{ 0.5f, 0.5f,-0.5f},{0,0,-1}},
    // +X
    {{ 0.5f,-0.5f, 0.5f},{1,0,0}}, {{ 0.5f,-0.5f,-0.5f},{1,0,0}}, {{ 0.5f, 0.5f,-0.5f},{1,0,0}}, {{ 0.5f, 0.5f, 0.5f},{1,0,0}},
    // -X
    {{-0.5f,-0.5f,-0.5f},{-1,0,0}}, {{-0.5f,-0.5f, 0.5f},{-1,0,0}}, {{-0.5f, 0.5f, 0.5f},{-1,0,0}}, {{-0.5f, 0.5f,-0.5f},{-1,0,0}},
    // +Y
    {{-0.5f, 0.5f, 0.5f},{0,1,0}}, {{ 0.5f, 0.5f, 0.5f},{0,1,0}}, {{ 0.5f, 0.5f,-0.5f},{0,1,0}}, {{-0.5f, 0.5f,-0.5f},{0,1,0}},
    // -Y
    {{-0.5f,-0.5f,-0.5f},{0,-1,0}}, {{ 0.5f,-0.5f,-0.5f},{0,-1,0}}, {{ 0.5f,-0.5f, 0.5f},{0,-1,0}}, {{-0.5f,-0.5f, 0.5f},{0,-1,0}},
};

constexpr uint32_t kCubeIndices[36] = {
    0,1,2, 2,3,0, 4,5,6, 6,7,4, 8,9,10, 10,11,8,
    12,13,14, 14,15,12, 16,17,18, 18,19,16, 20,21,22, 22,23,20,
};

void extract_frustum_planes(const Mat4& vp, float out_planes[6][4]) noexcept {
    // Gribb/Hartmann column-major plane extraction (rows of vp)
    auto row = [&](int r, int c) { return vp.m[c * 4 + r]; };
    auto set_plane = [&](int idx, float a, float b, float c, float d) {
        const float len = std::sqrt(a * a + b * b + c * c);
        const float inv = len > 1e-6f ? (1.0f / len) : 1.0f;
        out_planes[idx][0] = a * inv;
        out_planes[idx][1] = b * inv;
        out_planes[idx][2] = c * inv;
        out_planes[idx][3] = d * inv;
    };
    set_plane(0, row(3,0)+row(0,0), row(3,1)+row(0,1), row(3,2)+row(0,2), row(3,3)+row(0,3));
    set_plane(1, row(3,0)-row(0,0), row(3,1)-row(0,1), row(3,2)-row(0,2), row(3,3)-row(0,3));
    set_plane(2, row(3,0)+row(1,0), row(3,1)+row(1,1), row(3,2)+row(1,2), row(3,3)+row(1,3));
    set_plane(3, row(3,0)-row(1,0), row(3,1)-row(1,1), row(3,2)-row(1,2), row(3,3)-row(1,3));
    set_plane(4, row(2,0),          row(2,1),          row(2,2),          row(2,3));
    set_plane(5, row(3,0)-row(2,0), row(3,1)-row(2,1), row(3,2)-row(2,2), row(3,3)-row(2,3));
}

} // namespace

VoidResult ForwardPlusRenderer::initialize(rhi::RhiDevice& device, bool render_to_surface) noexcept {
    render_to_surface_ = render_to_surface;

    // Upload static unit cube mesh geometry
    cube_vb_ = device.create_buffer(rhi::BufferDesc{
        "CubeVertexBuffer",
        sizeof(kCubeVerts),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(kCubeVerts),
                               reinterpret_cast<const std::byte*>(kCubeVerts) + sizeof(kCubeVerts)),
    });
    cube_ib_ = device.create_buffer(rhi::BufferDesc{
        "CubeIndexBuffer",
        sizeof(kCubeIndices),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(kCubeIndices),
                               reinterpret_cast<const std::byte*>(kCubeIndices) + sizeof(kCubeIndices)),
    });

    frame_ubo_ = device.create_buffer(rhi::BufferDesc{
        "FrameGlobalsUBO", sizeof(GpuFrameGlobals),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});
    cull_ubo_ = device.create_buffer(rhi::BufferDesc{
        "CullUniformsUBO", sizeof(GpuCullUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});
    cluster_ubo_ = device.create_buffer(rhi::BufferDesc{
        "ClusterConfigUBO", sizeof(GpuClusterConfig),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});

    gpu_instance_buf_ = device.create_buffer(rhi::BufferDesc{
        "SceneInstanceStorage", kMaxInstances * sizeof(GpuInstanceInput),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});
    visible_indices_buf_ = device.create_buffer(rhi::BufferDesc{
        "VisibleIndicesStorage", kMaxInstances * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});
    indirect_buf_ = device.create_buffer(rhi::BufferDesc{
        "GpuIndirectDraws", sizeof(rhi::DrawIndexedIndirectCommand) * 4,
        static_cast<uint32_t>(rhi::BufferUsage::Indirect) | static_cast<uint32_t>(rhi::BufferUsage::Storage) |
            static_cast<uint32_t>(rhi::BufferUsage::CopyDst) | static_cast<uint32_t>(rhi::BufferUsage::CopySrc),
        {}});
    lights_buf_ = device.create_buffer(rhi::BufferDesc{
        "PointLightsStorage", kMaxLights * sizeof(GpuPointLight),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}});
    cluster_grid_buf_ = device.create_buffer(rhi::BufferDesc{
        "ClusterLightGrid", kTotalClusters * 64 * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst) |
            static_cast<uint32_t>(rhi::BufferUsage::CopySrc),
        {}});

    // BindGroupLayouts matching Slang-compiled WGSL
    constexpr uint32_t kVisCompute = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    constexpr uint32_t kVisVF = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex) |
                                static_cast<uint32_t>(rhi::ShaderVisibility::Fragment);

    cull_bgl_ = device.create_bind_group_layout({
        "CullBGL",
        {
            {0, kVisCompute, rhi::BindingKind::UniformBuffer, sizeof(GpuCullUniforms)},
            {1, kVisCompute, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
            {3, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    cull_bg_ = device.create_bind_group({
        "CullBG", cull_bgl_,
        {
            {0, cull_ubo_, 0, sizeof(GpuCullUniforms), {}, {}},
            {1, gpu_instance_buf_, 0, 0, {}, {}},
            {2, indirect_buf_, 0, 0, {}, {}},
            {3, visible_indices_buf_, 0, 0, {}, {}},
        },
    });

    cluster_bgl_ = device.create_bind_group_layout({
        "ClusterBGL",
        {
            {0, kVisCompute, rhi::BindingKind::UniformBuffer, sizeof(GpuClusterConfig)},
            {1, kVisCompute, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    cluster_bg_ = device.create_bind_group({
        "ClusterBG", cluster_bgl_,
        {
            {0, cluster_ubo_, 0, sizeof(GpuClusterConfig), {}, {}},
            {1, lights_buf_, 0, 0, {}, {}},
            {2, cluster_grid_buf_, 0, 0, {}, {}},
        },
    });

    fwd_g0_bgl_ = device.create_bind_group_layout({
        "ForwardG0BGL", {{0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuFrameGlobals)}}});
    fwd_g0_bg_ = device.create_bind_group({
        "ForwardG0BG", fwd_g0_bgl_, {{0, frame_ubo_, 0, sizeof(GpuFrameGlobals), {}, {}}}});

    fwd_g1_bgl_ = device.create_bind_group_layout({
        "ForwardG1BGL",
        {
            {0, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {1, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    fwd_g1_bg_ = device.create_bind_group({
        "ForwardG1BG", fwd_g1_bgl_,
        {
            {0, gpu_instance_buf_, 0, 0, {}, {}},
            {1, visible_indices_buf_, 0, 0, {}, {}},
        },
    });

    fwd_g2_bgl_ = device.create_bind_group_layout({
        "ForwardG2BGL",
        {
            {0, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {1, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    fwd_g2_bg_ = device.create_bind_group({
        "ForwardG2BG", fwd_g2_bgl_,
        {
            {0, lights_buf_, 0, 0, {}, {}},
            {1, cluster_grid_buf_, 0, 0, {}, {}},
        },
    });

    auto r_cull = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuCullCompute", shaders::kGpuCullWgsl, "", "", "cs_main", true, 0x01, 0, {cull_bgl_}, {},
        rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_cluster = device.create_pipeline_async(rhi::PipelineDesc{
        "ClusterLightCull", shaders::kClusterLightWgsl, "", "", "cs_main", true, 0x01, 0, {cluster_bgl_}, {},
        rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});

    rhi::VertexBufferLayoutDesc vlayout{
        sizeof(CubeVertex),
        {
            {rhi::VertexAttribFormat::Float32x3, 0, 0},
            {rhi::VertexAttribFormat::Float32x3, sizeof(float) * 3, 1},
        },
    };
    const auto color_fmt = render_to_surface_ ? rhi::TextureFormat::BGRA8Unorm : rhi::TextureFormat::RGBA8Unorm;
    auto r_fwd = device.create_pipeline_async(rhi::PipelineDesc{
        "PbrIblForwardPlus", shaders::kPbrForwardWgsl, "vs_main", "fs_main", "", false, 0x07, 0,
        {fwd_g0_bgl_, fwd_g1_bgl_, fwd_g2_bgl_}, {vlayout}, color_fmt, true, rhi::TextureFormat::Depth32Float, true, true});

    if (!r_cull || !r_cluster || !r_fwd) {
        return make_error(ErrorCode::InternalError, "failed to create Slang-WGSL Forward+ pipelines");
    }
    cull_pipe_ = *r_cull;
    cluster_light_pipe_ = *r_cluster;
    pbr_forward_pipe_ = *r_fwd;
    return {};
}

void ForwardPlusRenderer::ensure_render_targets(rhi::RhiDevice& device, uint32_t width, uint32_t height) noexcept {
    if (rt_width_ == width && rt_height_ == height && device.is_texture_alive(depth_tex_)) {
        return;
    }
    if (device.is_texture_alive(offscreen_color_)) device.destroy_texture(offscreen_color_);
    if (device.is_texture_alive(depth_tex_)) device.destroy_texture(depth_tex_);

    rt_width_ = width;
    rt_height_ = height;
    if (!render_to_surface_) {
        offscreen_color_ = device.create_texture(rhi::TextureDesc{
            "OffscreenColor", width, height, 1, 1, rhi::TextureFormat::RGBA8Unorm, true, false, true, false});
    }
    depth_tex_ = device.create_texture(rhi::TextureDesc{
        "MainDepth", width, height, 1, 1, rhi::TextureFormat::Depth32Float, true, false, false, false});
}

void ForwardPlusRenderer::build_and_render(rhi::RhiDevice& device,
                                           rhi::RenderGraph& graph,
                                           EcsWorld& world,
                                           const TransformSystem& transforms,
                                           const CameraState& camera,
                                           std::span<const PointLight> lights,
                                           uint32_t width,
                                           uint32_t height) noexcept {
    last_stats_ = RenderFrameStats{};
    const auto tier = device.capabilities().recommended_tier;
    last_stats_.csm_cascades = (tier == rhi::QualityTier::High) ? 4 : (tier == rhi::QualityTier::Medium ? 3 : 2);
    last_stats_.gtao_enabled = (tier == rhi::QualityTier::High);
    last_stats_.bloom_enabled = (tier != rhi::QualityTier::Low);

    ensure_render_targets(device, std::max(1u, width), std::max(1u, height));

    const Mat4 view = Mat4::look_at(camera.position, camera.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_zo(camera.fov_y_rad, camera.aspect, camera.z_near, camera.z_far);
    const Mat4 view_proj = proj * view;

    // Collect renderable instances
    std::vector<GpuInstanceInput> gpu_instances;
    indirect_cmds_.clear();
    const Vec3 cam_dir = (camera.target - camera.position).normalized();
    uint32_t idx = 0;
    world.each<Transform, MeshRenderer>([&](EntityId id, Transform& t, MeshRenderer& mr) {
        if ((mr.flags & 1u) == 0u) return;
        Mat4 wm = Mat4::from_trs(t.position, t.rotation, t.scale);
        if (const auto* wt = world.try_get<WorldTransform>(id)) {
            wm = wt->matrix;
        }
        gpu_instances.push_back(GpuInstanceInput{wm, {0.0f, 0.0f, 0.0f, 1.0f}});

        const Vec3 to_obj = t.position - camera.position;
        if (Vec3::dot(to_obj, cam_dir) < -10.0f) {
            ++last_stats_.culled_instances;
        } else {
            indirect_cmds_.push_back(rhi::DrawIndexedIndirectCommand{36, 1, 0, 0, idx});
            ++last_stats_.visible_instances;
        }
        ++idx;
    });

    const uint32_t inst_count = static_cast<uint32_t>(std::min<size_t>(gpu_instances.size(), kMaxInstances));
    if (inst_count > 0) {
        (void)device.write_buffer(gpu_instance_buf_, 0,
                                  std::as_bytes(std::span{gpu_instances}).subspan(0, inst_count * sizeof(GpuInstanceInput)));
    }
    // Pre-zero indirect args so GPU compute atomicAdd starts cleanly across all workgroups
    rhi::DrawIndexedIndirectCommand zero_cmd{36, 0, 0, 0, 0};
    (void)device.write_buffer(indirect_buf_, 0, std::as_bytes(std::span{&zero_cmd, 1}));

    GpuCullUniforms cull_u{};
    extract_frustum_planes(view_proj, cull_u.frustum_planes);
    cull_u.instance_count = inst_count;
    cull_u.index_count = 36;
    (void)device.write_buffer(cull_ubo_, 0, std::as_bytes(std::span{&cull_u, 1}));

    // Upload point lights in view space
    std::vector<GpuPointLight> gpu_lights;
    const uint32_t lcount = static_cast<uint32_t>(std::min<size_t>(lights.size(), kMaxLights));
    gpu_lights.reserve(lcount);
    for (uint32_t i = 0; i < lcount; ++i) {
        const Vec3 vp = view.transform_point(lights[i].position);
        gpu_lights.push_back(GpuPointLight{
            {vp.x, vp.y, vp.z, lights[i].radius},
            {lights[i].color.x, lights[i].color.y, lights[i].color.z, lights[i].intensity},
        });
    }
    if (!gpu_lights.empty()) {
        (void)device.write_buffer(lights_buf_, 0, std::as_bytes(std::span{gpu_lights}));
    }
    last_stats_.active_lights = lcount;

    GpuClusterConfig cl_cfg{};
    cl_cfg.grid_dim[0] = 16;
    cl_cfg.grid_dim[1] = 9;
    cl_cfg.grid_dim[2] = 24;
    cl_cfg.grid_dim[3] = lcount;
    cl_cfg.z_near = camera.z_near;
    cl_cfg.z_far = camera.z_far;
    (void)device.write_buffer(cluster_ubo_, 0, std::as_bytes(std::span{&cl_cfg, 1}));

    GpuFrameGlobals fg{};
    fg.view_proj = view_proj;
    fg.view_mat = view;
    fg.camera_pos_time[0] = camera.position.x;
    fg.camera_pos_time[1] = camera.position.y;
    fg.camera_pos_time[2] = camera.position.z;
    fg.screen_cluster[0] = std::max(1u, width);
    fg.screen_cluster[1] = std::max(1u, height);
    fg.screen_cluster[2] = static_cast<uint32_t>(camera.z_far * 100.0f);
    fg.screen_cluster[3] = 1u;
    (void)device.write_buffer(frame_ubo_, 0, std::as_bytes(std::span{&fg, 1}));

    // Build & execute declarative RenderGraph driving real WebGPU compute + indirect PBR render pass
    graph.reset();
    const auto rg_depth = graph.create_transient_texture({"DepthPrepass", width, height, rhi::TextureFormat::Depth32Float});
    const auto rg_cull = graph.create_transient_texture({"IndirectCullBuffer", 1, 1, rhi::TextureFormat::R32Uint});
    const auto rg_cluster = graph.create_transient_texture({"LightClusterGrid", 16, 9, rhi::TextureFormat::R32Uint});
    const auto rg_bb = graph.import_backbuffer("SwapchainBackbuffer", width, height);

    graph.add_pass("GpuFrustumOcclusionCull", {}, {rg_cull}, [&] {
        const uint32_t groups = std::max(1u, (inst_count + 63u) / 64u);
        if (inst_count > 0) {
            (void)device.submit_compute_pass(cull_pipe_, std::array{cull_bg_}, groups, 1, 1);
        }
    });
    graph.add_pass("ClusterLightCulling", {rg_depth}, {rg_cluster}, [&] {
        (void)device.submit_compute_pass(cluster_light_pipe_, std::array{cluster_bg_}, 4, 3, 6);
    });
    graph.add_pass("DepthPrePass", {}, {rg_depth}, [] {});
    graph.add_pass("PbrIblForwardPlus", {rg_depth, rg_cull, rg_cluster}, {rg_bb}, [&] {
        rhi::RenderPassSubmitDesc rpd;
        rpd.pipeline = pbr_forward_pipe_;
        rpd.bind_groups = {fwd_g0_bg_, fwd_g1_bg_, fwd_g2_bg_};
        rpd.vertex_buffer = cube_vb_;
        rpd.index_buffer = cube_ib_;
        if (inst_count > 0) {
            rpd.indirect_buffer = indirect_buf_;
        }
        rpd.color_target = render_to_surface_ ? rhi::RhiTextureHandle{} : offscreen_color_;
        rpd.depth_target = depth_tex_;
        rpd.clear_color = true;
        rpd.clear_depth = true;
        (void)device.submit_render_pass(rpd);
    });

    const auto compiled = graph.compile(device);
    graph.execute(compiled);

    last_stats_.executed_passes = static_cast<uint32_t>(compiled.execution_order.size());
    last_stats_.culled_passes = compiled.culled_passes;
    last_stats_.gpu_executed = device.has_webgpu_device();
}

} // namespace moonlite::render
