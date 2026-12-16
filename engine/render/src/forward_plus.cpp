#include "moonlite/render/forward_plus.hpp"
#include "moonlite/render/generated_shaders.hpp"
#include "moonlite/render/generated_webgl2_shaders.hpp"
#include "embedded_ui_font.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace moonlite::render {

namespace {

// Minimal ACES + gamma tonemap used on CPU software rasterizers (SwiftShader / llvmpipe). The full
// post_fx shader (GTAO/SSR/Bloom/FXAA/TAA branches) costs tens of milliseconds per 720p frame even
// when every effect is disabled, because branch/register pressure dominates software JIT code.
const char* const kPostFxLiteWgsl = R"WGSL(
struct LitePostU {
    width : u32,
    height : u32,
    gtao : f32,
    bloom : f32,
    exposure : f32,
    z_near : f32,
    z_far : f32,
    ssr : f32,
};
@group(0) @binding(0) var<uniform> uPost : LitePostU;
@group(0) @binding(1) var hdrColorTex : texture_2d<f32>;
@group(0) @binding(2) var linearSampler : sampler;

struct VsOut {
    @builtin(position) clip_pos : vec4<f32>,
    @location(0) uv : vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vid : u32) -> VsOut {
    let x = select(-1.0, 3.0, vid == 1u);
    let y = select(-1.0, 3.0, vid == 2u);
    var out : VsOut;
    out.clip_pos = vec4<f32>(x, y, 0.0, 1.0);
    out.uv = vec2<f32>(x * 0.5 + 0.5, 0.5 - y * 0.5);
    return out;
}

@fragment
fn fs_main(input : VsOut) -> @location(0) vec4<f32> {
    let hdr = textureSampleLevel(hdrColorTex, linearSampler, input.uv, 0.0).rgb;
    let x = max(hdr * uPost.exposure, vec3<f32>(0.0));
    let t = clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), vec3<f32>(0.0), vec3<f32>(1.0));
    let srgb = t * (t * (t * 0.305306011 + 0.682171111) + 0.012522878);
    return vec4<f32>(clamp(srgb, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
)WGSL";

struct alignas(16) GpuCullUniforms {
    float frustum_planes[6][4]{};
    Mat4 view_proj{Mat4::identity()};
    uint32_t instance_count{0};
    uint32_t index_count{36};
    uint32_t hiz_enabled{0};
    uint32_t hiz_width{0};
    uint32_t hiz_height{0};
    uint32_t pad0{0};
    uint32_t pad1{0};
    uint32_t pad2{0};
};
static_assert(sizeof(GpuCullUniforms) == 192);

struct alignas(16) GpuClusterConfig {
    Mat4 inv_proj{Mat4::identity()};
    uint32_t grid_dim[4]{16, 9, 24, 0};
    float z_near{0.1f};
    float z_far{500.0f};
    float pad0{0.0f};
    float pad1{0.0f};
};
static_assert(sizeof(GpuClusterConfig) == 96);

struct alignas(16) GpuDepthPassUniforms {
    Mat4 view_proj{Mat4::identity()};
};
static_assert(sizeof(GpuDepthPassUniforms) == 64);

struct alignas(16) GpuHizUniforms {
    uint32_t src_w{1};
    uint32_t src_h{1};
    uint32_t dst_w{1};
    uint32_t dst_h{1};
};
static_assert(sizeof(GpuHizUniforms) == 16);

struct alignas(16) GpuFrameGlobals {
    Mat4 view_proj{Mat4::identity()};
    Mat4 view_mat{Mat4::identity()};
    Mat4 shadow_view_proj[4]{};
    Mat4 spot_view_proj[8]{};
    float cascade_splits[4]{12.0f, 35.0f, 90.0f, 250.0f};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float light_dir_int[4]{0.577f, 0.577f, 0.577f, 3.0f};
    float light_color[4]{1.0f, 0.96f, 0.90f, 0.75f};
    uint32_t screen_cluster[4]{1280, 720, 50000, 4}; // w = shadow cascade count
    float clip_near_far[4]{0.1f, 500.0f, 1.0f, 0.0025f}; // z = useCluster, w = shadowBias
};
static_assert(sizeof(GpuFrameGlobals) == 992);

struct alignas(16) GpuMaterialParams {
    float base_color_factor[4]{0.82f, 0.35f, 0.22f, 1.0f};
    float pbr_params[4]{0.35f, 0.25f, 1.0f, 0.0f}; // roughness, metallic, ao, hasAlbedoTex
    float tex_flags[4]{0.0f, 0.0f, 0.0f, 0.0f};    // hasAlbedo, hasNormal, hasMetallicRoughness, hasAO
    float normal_scale_pad[4]{1.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuMaterialParams) == 64);

struct alignas(16) GpuPostFxUniforms {
    uint32_t width{1280};
    uint32_t height{720};
    float gtao_strength{0.65f};
    float bloom_intensity{0.45f};
    float exposure{1.15f};
    float z_near{0.1f};
    float z_far{500.0f};
    float ssr_strength{0.0f};
    float chromatic_aberration{0.0f};
    float shockwave_strength{0.0f};
    float shockwave_radius{0.0f};
    uint32_t debug_view{0};
    float shockwave_center_time[4]{0.5f, 0.5f, 0.0f, 0.0f};
    float aa_params[4]{0.15f, 1.0f, 0.0f, 0.0f}; // taaBlend, fxaaEnabled, taaEnabled, pad
};
static_assert(sizeof(GpuPostFxUniforms) == 80);

struct alignas(16) GpuUiUniforms {
    float screen_w{1280.0f};
    float screen_h{720.0f};
    float px_range{4.0f};
    float pad0{0.0f};
};
static_assert(sizeof(GpuUiUniforms) == 16);

struct alignas(16) GpuEditorGizmoUniforms {
    float camera_pos[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float camera_forward[4]{0.0f, 0.0f, -1.0f, 0.577f};
    float camera_right[4]{1.0f, 0.0f, 0.0f, 1.777f};
    float camera_up[4]{0.0f, 1.0f, 0.0f, 1.0f};
    float selected_origin[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float selected_scale[4]{1.0f, 1.0f, 1.0f, 0.0f};
    float gizmo_params[4]{0.0f, 0.0f, 1280.0f, 720.0f};
    uint32_t selected_entity_bits{0};
    uint32_t grid_enabled{0};
    uint32_t outline_enabled{0};
    uint32_t pad0{0};
};
static_assert(sizeof(GpuEditorGizmoUniforms) == 128);

struct RenderVertex {
    float pos[3];
    float normal[3];
    float uv[2];
};
static_assert(sizeof(RenderVertex) == 32);

constexpr RenderVertex kCubeVerts[24] = {
    {{-0.5f,-0.5f, 0.5f},{0,0,1},{0,0}}, {{ 0.5f,-0.5f, 0.5f},{0,0,1},{1,0}}, {{ 0.5f, 0.5f, 0.5f},{0,0,1},{1,1}}, {{-0.5f, 0.5f, 0.5f},{0,0,1},{0,1}},
    {{ 0.5f,-0.5f,-0.5f},{0,0,-1},{0,0}}, {{-0.5f,-0.5f,-0.5f},{0,0,-1},{1,0}}, {{-0.5f, 0.5f,-0.5f},{0,0,-1},{1,1}}, {{ 0.5f, 0.5f,-0.5f},{0,0,-1},{0,1}},
    {{ 0.5f,-0.5f, 0.5f},{1,0,0},{0,0}}, {{ 0.5f,-0.5f,-0.5f},{1,0,0},{1,0}}, {{ 0.5f, 0.5f,-0.5f},{1,0,0},{1,1}}, {{ 0.5f, 0.5f, 0.5f},{1,0,0},{0,1}},
    {{-0.5f,-0.5f,-0.5f},{-1,0,0},{0,0}}, {{-0.5f,-0.5f, 0.5f},{-1,0,0},{1,0}}, {{-0.5f, 0.5f, 0.5f},{-1,0,0},{1,1}}, {{-0.5f, 0.5f,-0.5f},{-1,0,0},{0,1}},
    {{-0.5f, 0.5f, 0.5f},{0,1,0},{0,0}}, {{ 0.5f, 0.5f, 0.5f},{0,1,0},{1,0}}, {{ 0.5f, 0.5f,-0.5f},{0,1,0},{1,1}}, {{-0.5f, 0.5f,-0.5f},{0,1,0},{0,1}},
    {{-0.5f,-0.5f,-0.5f},{0,-1,0},{0,0}}, {{ 0.5f,-0.5f,-0.5f},{0,-1,0},{1,0}}, {{ 0.5f,-0.5f, 0.5f},{0,-1,0},{1,1}}, {{-0.5f,-0.5f, 0.5f},{0,-1,0},{0,1}},
};

constexpr uint32_t kCubeIndices[36] = {
    0,1,2, 2,3,0, 4,5,6, 6,7,4, 8,9,10, 10,11,8,
    12,13,14, 14,15,12, 16,17,18, 18,19,16, 20,21,22, 22,23,20,
};

void extract_frustum_planes(const Mat4& vp, float out_planes[6][4]) noexcept {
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

std::vector<uint8_t> build_procedural_ibl_rgba8(uint32_t w, uint32_t h) noexcept {
    std::vector<uint8_t> px(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const float v = (float(y) + 0.5f) / float(h);
        const float theta = (0.5f - v) * 3.14159265f;
        const float ny = std::sin(theta);
        for (uint32_t x = 0; x < w; ++x) {
            const float sky = std::clamp(0.5f * ny + 0.5f, 0.0f, 1.0f);
            const float horizon = std::exp(-std::abs(ny) * 6.0f);
            const float r = std::clamp(0.14f * (1.0f - sky) + 0.36f * sky + 0.35f * horizon, 0.0f, 1.0f);
            const float g = std::clamp(0.15f * (1.0f - sky) + 0.52f * sky + 0.30f * horizon, 0.0f, 1.0f);
            const float b = std::clamp(0.20f * (1.0f - sky) + 0.85f * sky + 0.25f * horizon, 0.0f, 1.0f);
            const size_t idx = (size_t(y) * w + x) * 4;
            px[idx + 0] = static_cast<uint8_t>(r * 255.0f);
            px[idx + 1] = static_cast<uint8_t>(g * 255.0f);
            px[idx + 2] = static_cast<uint8_t>(b * 255.0f);
            px[idx + 3] = 255;
        }
    }
    return px;
}

std::vector<uint8_t> build_brdf_lut_rgba8(uint32_t w, uint32_t h) noexcept {
    std::vector<uint8_t> px(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const float rough = (float(y) + 0.5f) / float(h);
        for (uint32_t x = 0; x < w; ++x) {
            const float ndotv = (float(x) + 0.5f) / float(w);
            // Fast analytical Schlick-Smith environment BRDF approximation
            const float c0 = std::clamp(1.0f - rough * 0.65f, 0.1f, 0.99f);
            const float c1 = std::clamp(std::pow(1.0f - ndotv, 4.0f) * (1.0f - rough * 0.5f) * 0.45f, 0.0f, 1.0f);
            const size_t idx = (size_t(y) * w + x) * 4;
            px[idx + 0] = static_cast<uint8_t>(c0 * 255.0f);
            px[idx + 1] = static_cast<uint8_t>(c1 * 255.0f);
            px[idx + 2] = 0;
            px[idx + 3] = 255;
        }
    }
    return px;
}

std::vector<uint8_t> build_msdf_font_atlas_rgba8(uint32_t w, uint32_t h) noexcept {
    // 16x6 grid covering ASCII 32..127 with crisp rounded-box/diamond glyph signed distance fields
    std::vector<uint8_t> px(size_t(w) * h * 4);
    const float cell_w = float(w) / 16.0f;
    const float cell_h = float(h) / 6.0f;
    for (uint32_t y = 0; y < h; ++y) {
        const float ly = std::fmod(float(y) + 0.5f, cell_h) / cell_h - 0.5f;
        for (uint32_t x = 0; x < w; ++x) {
            const float lx = std::fmod(float(x) + 0.5f, cell_w) / cell_w - 0.5f;
            const float d = 0.34f - std::max(std::abs(lx), std::abs(ly));
            const uint8_t v = static_cast<uint8_t>(std::clamp(0.5f + d * 2.5f, 0.0f, 1.0f) * 255.0f);
            const size_t idx = (size_t(y) * w + x) * 4;
            px[idx + 0] = v;
            px[idx + 1] = v;
            px[idx + 2] = v;
            px[idx + 3] = 255;
        }
    }
    return px;
}

} // namespace

VoidResult ForwardPlusRenderer::initialize(rhi::RhiDevice& device, bool render_to_surface) noexcept {
    render_to_surface_ = render_to_surface;

    // Reset resource tables (meshes_[0] & meshes_[1] map to default unit cube)
    meshes_.clear();
    textures_.clear();
    material_bgs_.clear();
    materials_.clear();
    materials_.push_back(MaterialDesc{});
    materials_.push_back(MaterialDesc{});

    cube_vb_ = device.create_buffer(rhi::BufferDesc{
        "CubeVertexBuffer",
        sizeof(kCubeVerts),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(kCubeVerts),
                               reinterpret_cast<const std::byte*>(kCubeVerts) + sizeof(kCubeVerts)),
        true,
    });
    cube_ib_ = device.create_buffer(rhi::BufferDesc{
        "CubeIndexBuffer",
        sizeof(kCubeIndices),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(kCubeIndices),
                               reinterpret_cast<const std::byte*>(kCubeIndices) + sizeof(kCubeIndices)),
        true,
    });
    MeshSlot default_cube{cube_vb_, cube_ib_, {{0, 36, 0.0f}}, 1.0f, true};
    meshes_.push_back(default_cube); // 0
    meshes_.push_back(default_cube); // 1

    // UBOs retain CPU copies; high-churn GPU buffers disable retain_cpu_copy to save host RAM
    frame_ubo_ = device.create_buffer(rhi::BufferDesc{
        "FrameGlobalsUBO", sizeof(GpuFrameGlobals),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    mat_ubo_ = device.create_buffer(rhi::BufferDesc{
        "MaterialParamsUBO", sizeof(GpuMaterialParams),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    cull_ubo_ = device.create_buffer(rhi::BufferDesc{
        "CullUniformsUBO", sizeof(GpuCullUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    cluster_ubo_ = device.create_buffer(rhi::BufferDesc{
        "ClusterConfigUBO", sizeof(GpuClusterConfig),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    depth_pass_ubo_ = device.create_buffer(rhi::BufferDesc{
        "DepthPassUBO", sizeof(GpuDepthPassUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    for (int c = 0; c < 4; ++c) {
        shadow_pass_ubos_[c] = device.create_buffer(rhi::BufferDesc{
            "ShadowCascadeUBO", sizeof(GpuDepthPassUniforms),
            static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    }
    for (uint32_t s = 0; s < kMaxSpotShadows; ++s) {
        spot_pass_ubos_[s] = device.create_buffer(rhi::BufferDesc{
            "SpotShadowUBO", sizeof(GpuDepthPassUniforms),
            static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    }
    hiz_ubo_ = device.create_buffer(rhi::BufferDesc{
        "HiZUniformsUBO", sizeof(GpuHizUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    post_fx_ubo_ = device.create_buffer(rhi::BufferDesc{
        "PostFxUniformsUBO", sizeof(GpuPostFxUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    editor_gizmo_ubo_ = device.create_buffer(rhi::BufferDesc{
        "EditorGizmoUBO", sizeof(GpuEditorGizmoUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        {}, true});
    ui_ubo_ = device.create_buffer(rhi::BufferDesc{
        "UiUniformsUBO", sizeof(GpuUiUniforms),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, true});
    ui_vb_ = device.create_buffer(rhi::BufferDesc{
        "UiVertexBuffer", 4096 * sizeof(UiVertex),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    ui_ib_ = device.create_buffer(rhi::BufferDesc{
        "UiIndexBuffer", 6144 * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});

    gpu_instance_buf_ = device.create_buffer(rhi::BufferDesc{
        "SceneInstanceStorage", kMaxInstances * sizeof(GpuInstanceInput),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    instance_entity_id_buf_ = device.create_buffer(rhi::BufferDesc{
        "InstanceEntityIds", kMaxInstances * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    visible_indices_buf_ = device.create_buffer(rhi::BufferDesc{
        "VisibleIndicesStorage", kMaxInstances * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    indirect_buf_ = device.create_buffer(rhi::BufferDesc{
        "GpuIndirectDraws", sizeof(rhi::DrawIndexedIndirectCommand) * 4,
        static_cast<uint32_t>(rhi::BufferUsage::Indirect) | static_cast<uint32_t>(rhi::BufferUsage::Storage) |
            static_cast<uint32_t>(rhi::BufferUsage::CopyDst) | static_cast<uint32_t>(rhi::BufferUsage::CopySrc),
        {}, false});
    lights_buf_ = device.create_buffer(rhi::BufferDesc{
        "PointLightsStorage", kMaxLights * sizeof(GpuPointLight),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});
    cluster_grid_buf_ = device.create_buffer(rhi::BufferDesc{
        "ClusterLightGrid", kTotalClusters * 64 * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst) |
            static_cast<uint32_t>(rhi::BufferUsage::CopySrc),
        {}, false});
    std::vector<Mat4> id_bones(kMaxBones, Mat4::identity());
    bone_matrices_buf_ = device.create_buffer(rhi::BufferDesc{
        "BonePaletteStorage", kMaxBones * sizeof(Mat4),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(id_bones.data()),
                               reinterpret_cast<const std::byte*>(id_bones.data()) + kMaxBones * sizeof(Mat4)),
        true});
    hiz_buf_ = device.create_buffer(rhi::BufferDesc{
        "HiZDepthPyramid", 640 * 360 * sizeof(float),
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst), {}, false});

    // Samplers & Default Textures (IBL, BRDF LUT, White, MSDF Atlas, Shadow Atlas)
    linear_sampler_ = device.create_sampler(rhi::SamplerDesc{"LinearRepeatSampler", false, false, true});
    clamp_sampler_ = device.create_sampler(rhi::SamplerDesc{"LinearClampSampler", false, true, true});
    shadow_sampler_ = device.create_sampler(rhi::SamplerDesc{"ShadowComparisonSampler", true, true, true});

    shadow_atlas_ = device.create_texture(rhi::TextureDesc{
        "CsmShadowAtlas", kShadowAtlasSize, kShadowAtlasSize, 1, 1, rhi::TextureFormat::Depth32Float, true, false, false, false});
    spot_shadow_atlas_ = device.create_texture(rhi::TextureDesc{
        "SpotShadowAtlas", kSpotShadowAtlasSize, kSpotShadowAtlasSize, 1, 1, rhi::TextureFormat::Depth32Float, true, false, false, false});

    ibl_env_tex_ = device.create_texture(rhi::TextureDesc{
        "ProceduralIblEnvMap", 128, 64, 1, 1, rhi::TextureFormat::RGBA8Unorm, false, false, false, true});
    (void)device.write_texture_rgba8(ibl_env_tex_, 128, 64, build_procedural_ibl_rgba8(128, 64));

    brdf_lut_tex_ = device.create_texture(rhi::TextureDesc{
        "BrdfLutTex", 64, 64, 1, 1, rhi::TextureFormat::RGBA8Unorm, false, false, false, true});
    (void)device.write_texture_rgba8(brdf_lut_tex_, 64, 64, build_brdf_lut_rgba8(64, 64));

    default_white_tex_ = device.create_texture(rhi::TextureDesc{
        "DefaultWhiteTex", 4, 4, 1, 1, rhi::TextureFormat::RGBA8Unorm, false, false, false, true});
    std::vector<uint8_t> white_px(4 * 4 * 4, 255);
    (void)device.write_texture_rgba8(default_white_tex_, 4, 4, white_px);

    msdf_atlas_tex_ = device.create_texture(rhi::TextureDesc{
        "MsdfFontAtlas", 128, 48, 1, 1, rhi::TextureFormat::RGBA8Unorm, false, false, false, true});
    (void)device.write_texture_rgba8(msdf_atlas_tex_, 128, 48, build_msdf_font_atlas_rgba8(128, 48));

    textures_.push_back(TexSlot{default_white_tex_, {}, 1, 1});

    // BindGroupLayouts
    constexpr uint32_t kVisCompute = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    constexpr uint32_t kVisV = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex);
    constexpr uint32_t kVisVF = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex) |
                                static_cast<uint32_t>(rhi::ShaderVisibility::Fragment);

    cull_bgl_ = device.create_bind_group_layout({
        "CullBGL",
        {
            {0, kVisCompute, rhi::BindingKind::UniformBuffer, sizeof(GpuCullUniforms)},
            {1, kVisCompute, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
            {3, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
            {4, kVisCompute, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    cull_bg_ = device.create_bind_group({
        "CullBG", cull_bgl_,
        {
            {0, cull_ubo_, 0, sizeof(GpuCullUniforms), {}, {}},
            {1, gpu_instance_buf_, 0, 0, {}, {}},
            {2, indirect_buf_, 0, 0, {}, {}},
            {3, visible_indices_buf_, 0, 0, {}, {}},
            {4, hiz_buf_, 0, 0, {}, {}},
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

    depth_g0_bgl_ = device.create_bind_group_layout({
        "DepthPassG0BGL", {{0, kVisV, rhi::BindingKind::UniformBuffer, sizeof(GpuDepthPassUniforms)}}});
    depth_g1_bgl_ = device.create_bind_group_layout({
        "DepthPassG1BGL",
        {
            {0, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    depth_g0_bg_ = device.create_bind_group({
        "DepthPassG0BG", depth_g0_bgl_, {{0, depth_pass_ubo_, 0, sizeof(GpuDepthPassUniforms), {}, {}}}});
    depth_g1_bg_ = device.create_bind_group({
        "DepthPassG1BG", depth_g1_bgl_,
        {
            {0, gpu_instance_buf_, 0, 0, {}, {}},
            {1, visible_indices_buf_, 0, 0, {}, {}},
        },
    });
    for (int c = 0; c < 4; ++c) {
        shadow_g0_bgs_[c] = device.create_bind_group({
            "ShadowCascadeG0BG", depth_g0_bgl_, {{0, shadow_pass_ubos_[c], 0, sizeof(GpuDepthPassUniforms), {}, {}}}});
    }
    for (uint32_t s = 0; s < kMaxSpotShadows; ++s) {
        spot_g0_bgs_[s] = device.create_bind_group({
            "SpotShadowG0BG", depth_g0_bgl_, {{0, spot_pass_ubos_[s], 0, sizeof(GpuDepthPassUniforms), {}, {}}}});
    }

    hiz_bgl_ = device.create_bind_group_layout({
        "HiZBGL",
        {
            {0, kVisCompute, rhi::BindingKind::UniformBuffer, sizeof(GpuHizUniforms)},
            {1, kVisCompute, rhi::BindingKind::Texture2DDepth, 0},
            {2, kVisCompute, rhi::BindingKind::StorageBuffer, 0},
        },
    });

    fwd_g0_bgl_ = device.create_bind_group_layout({
        "ForwardG0BGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuFrameGlobals)},
            {1, kVisVF, rhi::BindingKind::Texture2DDepth, 0},
            {2, kVisVF, rhi::BindingKind::ComparisonSampler, 0},
            {3, kVisVF, rhi::BindingKind::Texture2D, 0},
            {4, kVisVF, rhi::BindingKind::Sampler, 0},
            {5, kVisVF, rhi::BindingKind::Texture2D, 0},
            {6, kVisVF, rhi::BindingKind::Texture2DDepth, 0},
        },
    });
    fwd_g0_bg_ = device.create_bind_group({
        "ForwardG0BG", fwd_g0_bgl_,
        {
            {0, frame_ubo_, 0, sizeof(GpuFrameGlobals), {}, {}},
            {1, {}, 0, 0, shadow_atlas_, {}},
            {2, {}, 0, 0, {}, shadow_sampler_},
            {3, {}, 0, 0, ibl_env_tex_, {}},
            {4, {}, 0, 0, {}, clamp_sampler_},
            {5, {}, 0, 0, brdf_lut_tex_, {}},
            {6, {}, 0, 0, spot_shadow_atlas_, {}},
        },
    });

    fwd_g1_bgl_ = device.create_bind_group_layout({
        "ForwardG1BGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuMaterialParams)},
            {1, kVisVF, rhi::BindingKind::Texture2D, 0},
            {2, kVisVF, rhi::BindingKind::Sampler, 0},
            {3, kVisVF, rhi::BindingKind::Texture2D, 0},
            {4, kVisVF, rhi::BindingKind::Texture2D, 0},
            {5, kVisVF, rhi::BindingKind::Texture2D, 0},
        },
    });
    fwd_g1_default_bg_ = device.create_bind_group({
        "ForwardG1DefaultBG", fwd_g1_bgl_,
        {
            {0, mat_ubo_, 0, sizeof(GpuMaterialParams), {}, {}},
            {1, {}, 0, 0, default_white_tex_, {}},
            {2, {}, 0, 0, {}, linear_sampler_},
            {3, {}, 0, 0, default_white_tex_, {}},
            {4, {}, 0, 0, default_white_tex_, {}},
            {5, {}, 0, 0, default_white_tex_, {}},
        },
    });
    textures_[0].mat_bg = fwd_g1_default_bg_;

    fwd_g2_bgl_ = device.create_bind_group_layout({
        "ForwardG2BGL",
        {
            {0, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {1, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {3, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {4, kVisVF, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    fwd_g2_bg_ = device.create_bind_group({
        "ForwardG2BG", fwd_g2_bgl_,
        {
            {0, gpu_instance_buf_, 0, 0, {}, {}},
            {1, visible_indices_buf_, 0, 0, {}, {}},
            {2, lights_buf_, 0, 0, {}, {}},
            {3, cluster_grid_buf_, 0, 0, {}, {}},
            {4, bone_matrices_buf_, 0, 0, {}, {}},
        },
    });

    post_fx_bgl_ = device.create_bind_group_layout({
        "PostFxBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuPostFxUniforms)},
            {1, kVisVF, rhi::BindingKind::Texture2D, 0},
            {2, kVisVF, rhi::BindingKind::Sampler, 0},
            {3, kVisVF, rhi::BindingKind::Texture2DDepth, 0},
            {4, kVisVF, rhi::BindingKind::Texture2D, 0},
        },
    });

    ui_bgl_ = device.create_bind_group_layout({
        "UiOverlayBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuUiUniforms)},
            {1, kVisVF, rhi::BindingKind::Texture2D, 0},
            {2, kVisVF, rhi::BindingKind::Sampler, 0},
        },
    });
    ui_bg_ = device.create_bind_group({
        "UiOverlayBG", ui_bgl_,
        {
            {0, ui_ubo_, 0, sizeof(GpuUiUniforms), {}, {}},
            {1, {}, 0, 0, msdf_atlas_tex_, {}},
            {2, {}, 0, 0, {}, clamp_sampler_},
        },
    });

    editor_gizmo_bgl_ = device.create_bind_group_layout({
        "EditorGizmoBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(GpuEditorGizmoUniforms)},
            {1, kVisVF, rhi::BindingKind::Texture2DUint, 0},
        },
    });

    pick_g1_bgl_ = device.create_bind_group_layout({
        "PickG1BGL",
        {
            {0, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    pick_g1_bg_ = device.create_bind_group({
        "PickG1BG", pick_g1_bgl_,
        {
            {0, gpu_instance_buf_, 0, 0, {}, {}},
            {1, visible_indices_buf_, 0, 0, {}, {}},
            {2, instance_entity_id_buf_, 0, 0, {}, {}},
        },
    });

    // WebGL2 fallback data textures (replacing SSBOs on GLES 3.00)
    gl2_instance_tex_ = device.create_texture(rhi::TextureDesc{
        "Gl2InstancesTex", 128, 256, 1, 1, rhi::TextureFormat::RGBA32Float, false, false, false, true});
    gl2_visible_tex_ = device.create_texture(rhi::TextureDesc{
        "Gl2VisibleTex", 128, 32, 1, 1, rhi::TextureFormat::R32Float, false, false, false, true});
    gl2_entity_id_tex_ = device.create_texture(rhi::TextureDesc{
        "Gl2EntityIdTex", 128, 32, 1, 1, rhi::TextureFormat::R32Float, false, false, false, true});
    gl2_bone_tex_ = device.create_texture(rhi::TextureDesc{
        "Gl2BonesTex", 4, 256, 1, 1, rhi::TextureFormat::RGBA32Float, false, false, false, true});

    gl2_fwd_g2_bgl_ = device.create_bind_group_layout({
        "Gl2ForwardG2BGL",
        {
            {0, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
            {1, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
            {4, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
        },
    });
    gl2_fwd_g2_bg_ = device.create_bind_group({
        "Gl2ForwardG2BG", gl2_fwd_g2_bgl_,
        {
            {0, {}, 0, 0, gl2_instance_tex_, {}},
            {1, {}, 0, 0, gl2_visible_tex_, {}},
            {4, {}, 0, 0, gl2_bone_tex_, {}},
        },
    });
    gl2_pick_g1_bgl_ = device.create_bind_group_layout({
        "Gl2PickG1BGL",
        {
            {0, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
            {1, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
            {2, kVisV, rhi::BindingKind::Texture2DUnfilterableFloat, 0},
        },
    });
    gl2_pick_g1_bg_ = device.create_bind_group({
        "Gl2PickG1BG", gl2_pick_g1_bgl_,
        {
            {0, {}, 0, 0, gl2_instance_tex_, {}},
            {1, {}, 0, 0, gl2_visible_tex_, {}},
            {2, {}, 0, 0, gl2_entity_id_tex_, {}},
        },
    });

    // Pipelines are created through create_pipelines() so shader hot reload can rebuild them.
    if (auto r = create_pipelines(device); !r) return r;

    if (auto r = particles_.initialize(device); !r) return r;
    if (auto r = swarm_.initialize(device, cube_vb_, cube_ib_, 36); !r) return r;
    if (auto r = bullets_.initialize(device); !r) return r;

    last_device_gen_ = device.stats().device_generation;
    pending_bones_.assign(kMaxBones, Mat4::identity());
    bones_dirty_ = false;
    scratch_instances_.reserve(256);
    scratch_entity_ids_.reserve(256);
    scratch_mesh_ids_.reserve(256);
    scratch_mat_ids_.reserve(256);
    scratch_lights_.reserve(64);
    return {};
}

uint32_t ForwardPlusRenderer::register_mesh(rhi::RhiDevice& device, const MeshAsset& mesh) noexcept {
    if (mesh.vertices.empty() || mesh.indices.empty()) return 0;

    const Vec3 center = mesh.bounds.center();
    const Vec3 ext = mesh.bounds.extents();
    const float bound_r = std::max(0.25f, ext.length());

    std::vector<RenderVertex> verts(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& q = mesh.vertices[i];
        verts[i].pos[0] = center.x + (float(q.pos[0]) / 32767.0f) * ext.x;
        verts[i].pos[1] = center.y + (float(q.pos[1]) / 32767.0f) * ext.y;
        verts[i].pos[2] = center.z + (float(q.pos[2]) / 32767.0f) * ext.z;
        verts[i].normal[0] = float(q.normal[0]) / 32767.0f;
        verts[i].normal[1] = float(q.normal[1]) / 32767.0f;
        verts[i].normal[2] = float(q.normal[2]) / 32767.0f;
        verts[i].uv[0] = float(q.uv[0]) / 32767.0f;
        verts[i].uv[1] = float(q.uv[1]) / 32767.0f;
    }

    auto vb = device.create_buffer(rhi::BufferDesc{
        "MeshAssetVB", verts.size() * sizeof(RenderVertex),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(verts.data()),
                               reinterpret_cast<const std::byte*>(verts.data()) + verts.size() * sizeof(RenderVertex)),
        true});
    auto ib = device.create_buffer(rhi::BufferDesc{
        "MeshAssetIB", mesh.indices.size() * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(mesh.indices.data()),
                               reinterpret_cast<const std::byte*>(mesh.indices.data()) + mesh.indices.size() * sizeof(uint32_t)),
        true});

    std::vector<MeshLod> lods = mesh.lods;
    if (lods.empty()) {
        lods.push_back(MeshLod{0, static_cast<uint32_t>(mesh.indices.size()), 0.0f});
    }
    const uint32_t id = static_cast<uint32_t>(meshes_.size());
    meshes_.push_back(MeshSlot{vb, ib, std::move(lods), bound_r, true});
    return id;
}

uint32_t ForwardPlusRenderer::register_ktx2_texture(rhi::RhiDevice& device, const Ktx2Texture& ktx) noexcept {
    if (ktx.levels.empty()) return 0;
    const uint32_t total_mips = static_cast<uint32_t>(ktx.levels.size());
    const auto& caps = device.capabilities();
    const Ktx2Compression comp = ktx.compression();
    rhi::TextureFormat fmt = rhi::TextureFormat::RGBA8Unorm;
    bool upload_compressed = false;
    if (comp == Ktx2Compression::BC7 && caps.supports_bc7) {
        fmt = rhi::TextureFormat::BC7RGBAUnorm;
        upload_compressed = true;
    } else if (comp == Ktx2Compression::ASTC4x4 && caps.supports_astc) {
        fmt = rhi::TextureFormat::ASTC4x4Unorm;
        upload_compressed = true;
    }
    auto tex = device.create_texture(rhi::TextureDesc{
        "Ktx2AlbedoTex", ktx.pixel_width, ktx.pixel_height, total_mips, 1,
        fmt, false, false, false, true});

    auto upload_level = [&](uint32_t m, rhi::RhiDevice& dev) {
        const auto& lv = ktx.levels[m];
        if (upload_compressed) {
            if (auto blocks = ktx.decode_level_storage(m)) {
                (void)dev.write_texture_mip_compressed(tex, m, lv.width, lv.height, fmt, *blocks);
            }
        } else if (auto px = ktx.decode_level_rgba8(m)) {
            (void)dev.write_texture_mip_rgba8(tex, m, lv.width, lv.height, *px);
        }
    };

    // Progressive low-mip-first: upload smallest mip immediately
    const uint32_t lowest = total_mips - 1;
    upload_level(lowest, device);
    // Enqueue higher-resolution mips for time-sliced 2ms upload queue (payloads decoded up
    // front so the queued lambda owns all data it needs).
    for (uint32_t m = lowest; m-- > 0;) {
        const auto& lv = ktx.levels[m];
        std::shared_ptr<std::vector<uint8_t>> payload;
        if (upload_compressed) {
            if (auto blocks = ktx.decode_level_storage(m)) {
                payload = std::make_shared<std::vector<uint8_t>>(std::move(*blocks));
            }
        } else {
            if (auto px = ktx.decode_level_rgba8(m)) {
                payload = std::make_shared<std::vector<uint8_t>>(std::move(*px));
            }
        }
        if (!payload) continue;
        const uint32_t mw = lv.width;
        const uint32_t mh = lv.height;
        upload_queue_.enqueue([tex, m, mw, mh, fmt, upload_compressed, payload](rhi::RhiDevice& dev) {
            if (upload_compressed) {
                (void)dev.write_texture_mip_compressed(tex, m, mw, mh, fmt, *payload);
            } else {
                (void)dev.write_texture_mip_rgba8(tex, m, mw, mh, *payload);
            }
        });
    }

    auto bg = device.create_bind_group({
        "ForwardG1Ktx2BG", fwd_g1_bgl_,
        {
            {0, mat_ubo_, 0, sizeof(GpuMaterialParams), {}, {}},
            {1, {}, 0, 0, tex, {}},
            {2, {}, 0, 0, {}, linear_sampler_},
            {3, {}, 0, 0, default_white_tex_, {}},
            {4, {}, 0, 0, default_white_tex_, {}},
            {5, {}, 0, 0, default_white_tex_, {}},
        },
    });
    const uint32_t id = static_cast<uint32_t>(textures_.size());
    textures_.push_back(TexSlot{tex, bg, 1, total_mips});
    return id;
}

void ForwardPlusRenderer::set_material(uint32_t material_id, const MaterialDesc& mat) noexcept {
    if (material_id >= materials_.size()) {
        materials_.resize(material_id + 1);
    }
    materials_[material_id] = mat;
}

bool ForwardPlusRenderer::configure_material_textures(rhi::RhiDevice& device, uint32_t material_id,
                                                      uint32_t albedo_tex_id, uint32_t normal_tex_id,
                                                      uint32_t metallic_roughness_tex_id,
                                                      uint32_t ao_tex_id) noexcept {
    if (material_id == 0) return false;
    if (material_id >= material_bgs_.size()) material_bgs_.resize(material_id + 1);
    if (material_bgs_[material_id]) device.destroy_bind_group(material_bgs_[material_id]);
    auto tex_or_default = [&](uint32_t id) -> rhi::RhiTextureHandle {
        if (id > 0 && id < textures_.size() && textures_[id].tex) return textures_[id].tex;
        return default_white_tex_;
    };
    auto bg = device.create_bind_group({
        "ForwardG1MaterialBG", fwd_g1_bgl_,
        {
            {0, mat_ubo_, 0, sizeof(GpuMaterialParams), {}, {}},
            {1, {}, 0, 0, tex_or_default(albedo_tex_id), {}},
            {2, {}, 0, 0, {}, linear_sampler_},
            {3, {}, 0, 0, tex_or_default(normal_tex_id), {}},
            {4, {}, 0, 0, tex_or_default(metallic_roughness_tex_id), {}},
            {5, {}, 0, 0, tex_or_default(ao_tex_id), {}},
        },
    });
    if (!bg) return false;
    material_bgs_[material_id] = bg;
    return true;
}

void ForwardPlusRenderer::set_bone_matrices(std::span<const Mat4> bones) noexcept {
    if (pending_bones_.size() < kMaxBones) {
        pending_bones_.resize(kMaxBones, Mat4::identity());
    }
    const size_t n = std::min<size_t>(bones.size(), kMaxBones);
    for (size_t i = 0; i < n; ++i) {
        pending_bones_[i] = bones[i];
    }
    bones_dirty_ = true;
}

void ForwardPlusRenderer::queue_ui_rect(float x, float y, float w, float h, float r, float g, float b, float a) noexcept {
    queued_ui_quads_.push_back(UiQuadCmd{x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, {r, g, b, a}, 0});
}

void ForwardPlusRenderer::queue_ui_text(float x, float y, float scale, std::string_view text, float r, float g, float b, float a) noexcept {
    const float gw = 8.0f * scale;
    const float gh = 10.0f * scale;
    float pen_x = x;
    float pen_y = y;
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c0 = static_cast<unsigned char>(text[i]);
        uint32_t cp = c0;
        size_t n = 1;
        if ((c0 & 0xE0u) == 0xC0u && i + 1 < text.size()) {
            cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            n = 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < text.size()) {
            cp = ((c0 & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
            n = 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < text.size()) {
            cp = ((c0 & 0x07u) << 18) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
            n = 4;
        }
        i += n;
        if (cp == '\n') {
            pen_x = x;
            pen_y += ui_font_ttf_active_ ? ui_font_atlas_.line_height() * scale : gh * 1.2f;
            continue;
        }
        if (ui_font_ttf_active_) {
            const size_t dynamic_before = ui_font_atlas_.dynamic_glyph_count();
            const GlyphMetrics* gm = ui_font_atlas_.ensure_glyph(cp);
            if (!gm) gm = ui_font_atlas_.ensure_glyph('?');
            if (!gm) continue;
            // Only flag the atlas texture dirty when a new glyph was actually rasterized;
            // otherwise every frame would re-upload the whole atlas.
            if (ui_font_atlas_.dynamic_glyph_count() != dynamic_before) {
                ui_font_atlas_dirty_ = true;
            }
            if (gm->width > 0.0f && gm->height > 0.0f) {
                // pen_y anchors the top of the text line (same convention as the built-in atlas):
                // add the font ascent so glyph bitmap boxes (baseline-relative) align properly.
                queued_ui_quads_.push_back(UiQuadCmd{
                    pen_x + gm->x_offset * scale,
                    pen_y + (ui_font_atlas_.ascent() + gm->y_offset) * scale,
                    gm->width * scale,
                    gm->height * scale,
                    gm->u0, gm->v0, gm->u1, gm->v1,
                    {r, g, b, a}, 2});
            }
            pen_x += gm->advance * scale;
            continue;
        }
        // Built-in 16x6 atlas covers ASCII; CJK/non-ASCII falls back to the '?' glyph cell
        // with a double-cell advance so mixed Chinese/English HUD layout stays readable.
        const bool ascii = (cp >= 32u && cp <= 127u);
        const uint32_t idx = ascii ? static_cast<uint32_t>(cp - 32u) : static_cast<uint32_t>('?' - 32);
        const float u0 = float(idx % 16u) / 16.0f;
        const float v0 = float(idx / 16u) / 6.0f;
        queued_ui_quads_.push_back(UiQuadCmd{
            pen_x, pen_y, gw * 0.9f, gh,
            u0, v0, u0 + (1.0f / 16.0f), v0 + (1.0f / 6.0f),
            {r, g, b, a}, 1});
        pen_x += ascii ? gw : gw * 1.3f;
    }
}

float ForwardPlusRenderer::measure_ui_text(std::string_view text, float scale) noexcept {
    if (!ui_font_ttf_active_ || ui_font_atlas_.width() == 0) return 0.0f;
    const size_t dynamic_before = ui_font_atlas_.dynamic_glyph_count();
    (void)ui_font_atlas_.ensure_glyphs(text);
    if (ui_font_atlas_.dynamic_glyph_count() != dynamic_before) {
        ui_font_atlas_dirty_ = true;
    }
    return ui_font_atlas_.measure_text(text, scale).x;
}

bool ForwardPlusRenderer::load_ui_font_ttf(rhi::RhiDevice& device, std::span<const std::byte> ttf_bytes,
                                           float pixel_height, uint32_t atlas_w, uint32_t atlas_h) noexcept {
    auto loaded = FontAtlas::load_ttf(ttf_bytes, pixel_height, atlas_w, atlas_h);
    if (!loaded) return false;
    ui_font_atlas_ = std::move(*loaded);
    ui_font_pixel_height_ = pixel_height;
    ui_font_ttf_active_ = true;
    ui_font_atlas_dirty_ = false;

    if (device.is_texture_alive(msdf_atlas_tex_)) {
        device.destroy_texture(msdf_atlas_tex_);
    }
    msdf_atlas_tex_ = device.create_texture(rhi::TextureDesc{
        "UiTtfFontAtlas", ui_font_atlas_.width(), ui_font_atlas_.height(), 1, 1,
        rhi::TextureFormat::RGBA8Unorm, false, false, false, true});
    (void)device.write_texture_rgba8(msdf_atlas_tex_, ui_font_atlas_.width(), ui_font_atlas_.height(),
                                     ui_font_atlas_.rgba8());
    if (ui_bg_) device.destroy_bind_group(ui_bg_);
    ui_bg_ = device.create_bind_group({
        "UiOverlayBG", ui_bgl_,
        {
            {0, ui_ubo_, 0, sizeof(GpuUiUniforms), {}, {}},
            {1, {}, 0, 0, msdf_atlas_tex_, {}},
            {2, {}, 0, 0, {}, clamp_sampler_},
        },
    });
    return true;
}

bool ForwardPlusRenderer::load_ui_font_system(rhi::RhiDevice& device, float pixel_height) noexcept {
#if defined(__EMSCRIPTEN__)
    // Browsers expose no OS font files: load the multilingual fallback font (ASCII + GB2312
    // Hanzi subset) that moonlite_render embeds into the virtual FS at /moonlite/ui_font.ttf.
    if (std::FILE* f = std::fopen("/moonlite/ui_font.ttf", "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::rewind(f);
        if (sz > 16) {
            std::vector<std::byte> bytes(static_cast<size_t>(sz));
            const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
            std::fclose(f);
            // Noto's tall em box at 14 px reads small on a 720p HUD; rasterize slightly larger.
            const float ui_px = (pixel_height < 16.0f) ? pixel_height * 1.16f : pixel_height;
            if (got == bytes.size() && load_ui_font_ttf(device, bytes, ui_px, 1024, 1024)) {
                return true;
            }
        } else {
            std::fclose(f);
        }
    }
    // Fallback: tiny ASCII-only embedded subset so text stays readable even without the VFS font.
    const std::span<const std::byte> embedded(
        reinterpret_cast<const std::byte*>(embedded_ui_font::kTtf), embedded_ui_font::kTtfSize);
    return load_ui_font_ttf(device, embedded, pixel_height, 512, 512);
#else
    static const char* const kCandidates[] = {
#if defined(_WIN32)
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/simsun.ttc",
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf",
#elif defined(__APPLE__)
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/STHeiti Medium.ttc",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
#else
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-DemiLight.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
#endif
    };
    for (const char* path : kCandidates) {
        std::FILE* f = std::fopen(path, "rb");
        if (!f) continue;
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::rewind(f);
        if (sz <= 0) {
            std::fclose(f);
            continue;
        }
        std::vector<std::byte> bytes(static_cast<size_t>(sz));
        const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
        if (got != bytes.size()) continue;
        if (load_ui_font_ttf(device, bytes, pixel_height, 1024, 1024)) return true;
    }
    return false;
#endif
}

void ForwardPlusRenderer::ensure_render_targets(rhi::RhiDevice& device,
                                                  uint32_t out_w,
                                                  uint32_t out_h,
                                                  uint32_t scene_w,
                                                  uint32_t scene_h) noexcept {
    if (out_width_ == out_w && out_height_ == out_h &&
        scene_width_ == scene_w && scene_height_ == scene_h &&
        device.is_texture_alive(hdr_color_) && device.is_texture_alive(depth_tex_)) {
        return;
    }

    if (device.is_texture_alive(offscreen_color_)) device.destroy_texture(offscreen_color_);
    if (device.is_texture_alive(hdr_color_)) device.destroy_texture(hdr_color_);
    if (device.is_texture_alive(taa_history_tex_)) device.destroy_texture(taa_history_tex_);
    if (device.is_texture_alive(depth_tex_)) device.destroy_texture(depth_tex_);
    if (device.is_texture_alive(pick_tex_)) device.destroy_texture(pick_tex_);
    taa_history_valid_ = false;
    if (hiz_bg_) { device.destroy_bind_group(hiz_bg_); hiz_bg_ = {}; }
    if (post_fx_bg_) { device.destroy_bind_group(post_fx_bg_); post_fx_bg_ = {}; }
    if (editor_gizmo_bg_) { device.destroy_bind_group(editor_gizmo_bg_); editor_gizmo_bg_ = {}; }

    out_width_ = out_w;
    out_height_ = out_h;
    scene_width_ = scene_w;
    scene_height_ = scene_h;
    hiz_width_ = std::max(1u, scene_w / 2u);
    hiz_height_ = std::max(1u, scene_h / 2u);
    hiz_valid_ = false;

    const auto& caps = device.capabilities();
    const auto hdr_fmt = caps.supports_color_buffer_float ? rhi::TextureFormat::RGBA16Float : rhi::TextureFormat::RGBA8Unorm;
    const auto pick_fmt = caps.supports_r32uint_render_target ? rhi::TextureFormat::R32Uint : rhi::TextureFormat::RGBA8Unorm;

    if (!render_to_surface_) {
        offscreen_color_ = device.create_texture(rhi::TextureDesc{
            "OffscreenColor", out_w, out_h, 1, 1, rhi::TextureFormat::RGBA8Unorm, true, false, true, false});
    }
    hdr_color_ = device.create_texture(rhi::TextureDesc{
        "SceneHdrColor", scene_w, scene_h, 1, 1, hdr_fmt, true, false, true, false});
    taa_history_tex_ = device.create_texture(rhi::TextureDesc{
        "TaaHistoryColor", scene_w, scene_h, 1, 1, hdr_fmt, false, false, false, true});
    depth_tex_ = device.create_texture(rhi::TextureDesc{
        "MainDepth", scene_w, scene_h, 1, 1, rhi::TextureFormat::Depth32Float, true, false, false, false});
    pick_tex_ = device.create_texture(rhi::TextureDesc{
        "ObjectIdPickTex", scene_w, scene_h, 1, 1, pick_fmt, true, false, true, false});
    if (editor_gizmo_bgl_ && editor_gizmo_ubo_) {
        editor_gizmo_bg_ = device.create_bind_group({
            "EditorGizmoBG", editor_gizmo_bgl_,
            {
                {0, editor_gizmo_ubo_, 0, sizeof(GpuEditorGizmoUniforms), {}, {}},
                {1, {}, 0, 0, pick_tex_, {}},
            },
        });
    }

    hiz_bg_ = device.create_bind_group({
        "HiZDownsampleBG", hiz_bgl_,
        {
            {0, hiz_ubo_, 0, sizeof(GpuHizUniforms), {}, {}},
            {1, {}, 0, 0, depth_tex_, {}},
            {2, hiz_buf_, 0, 0, {}, {}},
        },
    });
    post_fx_bg_ = device.create_bind_group({
        "PostFxBG", post_fx_bgl_,
        {
            {0, post_fx_ubo_, 0, sizeof(GpuPostFxUniforms), {}, {}},
            {1, {}, 0, 0, hdr_color_, {}},
            {2, {}, 0, 0, {}, clamp_sampler_},
            {3, {}, 0, 0, depth_tex_, {}},
            {4, {}, 0, 0, taa_history_tex_, {}},
        },
    });
}

std::string ForwardPlusRenderer::shader_source(std::string_view stem, const char* fallback) const {
    if (const auto it = shader_overrides_.find(std::string(stem)); it != shader_overrides_.end()) {
        return it->second;
    }
    return std::string(fallback);
}

TaskId ForwardPlusRenderer::register_pipeline_prewarm(TaskGraph& tg, rhi::RhiDevice& device) noexcept {
    return tg.add_task("Render.PipelinePrewarm", [this, &device]() -> Result<TaskState> {
        return pipelines_ready(device) ? TaskState::Completed : TaskState::Running;
    });
}

bool ForwardPlusRenderer::pipelines_ready(rhi::RhiDevice& device) const noexcept {
    if (device.capabilities().is_webgl2()) {
        const rhi::RhiPipelineHandle gl2_handles[] = {
            pbr_forward_lite_pipe_, pbr_transparent_lite_pipe_, skybox_pipe_,
            post_fx_lite_pipe_, ui_overlay_pipe_, pick_pipe_, editor_gizmo_pipe_,
        };
        for (const auto h : gl2_handles) {
            if (!device.is_pipeline_ready(h)) return false;
        }
        return true;
    }
    const rhi::RhiPipelineHandle handles[] = {
        cull_pipe_, cluster_light_pipe_, hiz_pipe_, depth_prepass_pipe_, shadow_depth_pipe_,
        pbr_forward_pipe_, pbr_transparent_pipe_, skybox_pipe_, post_fx_pipe_, ui_overlay_pipe_, pick_pipe_,
        editor_gizmo_pipe_,
    };
    for (const auto h : handles) {
        if (!device.is_pipeline_ready(h)) return false;
    }
    return true;
}
bool ForwardPlusRenderer::has_shader_override(std::string_view stem) const noexcept {
    return shader_overrides_.find(std::string(stem)) != shader_overrides_.end();
}

VoidResult ForwardPlusRenderer::create_pipelines(rhi::RhiDevice& device) noexcept {
    // Vertex layouts matching Slang -> WGSL locations
    rhi::VertexBufferLayoutDesc vlayout{
        sizeof(RenderVertex),
        {
            {rhi::VertexAttribFormat::Float32x3, 0, 0},
            {rhi::VertexAttribFormat::Float32x3, sizeof(float) * 3, 1},
            {rhi::VertexAttribFormat::Float32x2, sizeof(float) * 6, 2},
        },
    };
    rhi::VertexBufferLayoutDesc ui_vlayout{
        sizeof(UiVertex),
        {
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, pos), 0},
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, is_msdf), 1}, // @location(1) isMsdf (first float)
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, uv), 2},      // @location(2) uv
            {rhi::VertexAttribFormat::Float32x4, offsetof(UiVertex, color), 3},   // @location(3) color
        },
    };
    const auto out_fmt = render_to_surface_
                             ? (device.has_graphics_device() ? device.surface_format()
                                                             : rhi::TextureFormat::BGRA8Unorm)
                             : rhi::TextureFormat::RGBA8Unorm;
    surface_color_format_ = out_fmt;

    auto r_cull = device.create_pipeline_async(rhi::PipelineDesc{
        "GpuCullCompute", shader_source("gpu_cull", shaders::kGpuCullWgsl), "", "", "cs_main", true, 0x01, 0,
        {cull_bgl_}, {}, rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_cluster = device.create_pipeline_async(rhi::PipelineDesc{
        "ClusterLightCull", shader_source("cluster_light", shaders::kClusterLightWgsl), "", "", "cs_main", true, 0x01, 0,
        {cluster_bgl_}, {}, rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_hiz = device.create_pipeline_async(rhi::PipelineDesc{
        "HiZDownsampleCompute", shader_source("hiz_downsample", shaders::kHizDownsampleWgsl), "", "", "cs_main", true,
        0x01, 0, {hiz_bgl_}, {}, rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_depth = device.create_pipeline_async(rhi::PipelineDesc{
        "DepthPrePassPipe", shader_source("depth_prepass", shaders::kDepthPrepassWgsl), "vs_main", "", "", false, 0x03, 0,
        {depth_g0_bgl_, depth_g1_bgl_}, {vlayout}, rhi::TextureFormat::RGBA8Unorm, true,
        rhi::TextureFormat::Depth32Float, true, true, true, false, false});
    auto r_shadow = device.create_pipeline_async(rhi::PipelineDesc{
        "ShadowCsmPipe", shader_source("depth_prepass", shaders::kDepthPrepassWgsl), "vs_main", "", "", false, 0x03, 0,
        {depth_g0_bgl_, depth_g1_bgl_}, {vlayout}, rhi::TextureFormat::RGBA8Unorm, true,
        rhi::TextureFormat::Depth32Float, true, false, true, false, false});
    auto r_fwd = device.create_pipeline_async(rhi::PipelineDesc{
        "PbrIblForwardPlus", shader_source("pbr_forward", shaders::kPbrForwardWgsl), "vs_main", "fs_main", "", false, 0x07, 0,
        {fwd_g0_bgl_, fwd_g1_bgl_, fwd_g2_bgl_}, {vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, true, false, false, false});
    auto r_trans = device.create_pipeline_async(rhi::PipelineDesc{
        "PbrTransparentPipe", shader_source("pbr_forward", shaders::kPbrForwardWgsl), "vs_main", "fs_main", "", false, 0x07, 0,
        {fwd_g0_bgl_, fwd_g1_bgl_, fwd_g2_bgl_}, {vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, false, false, true, false});
    auto r_fwd_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "PbrForwardLitePipe", shaders::kPbrForwardLiteWgsl, "vs_main", "fs_main", "", false, 0x07, 0,
        {fwd_g0_bgl_, fwd_g1_bgl_, fwd_g2_bgl_}, {vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, true, true, false, false, false, false,
        webgl2_shaders::kPbrForwardLiteGlslVs, webgl2_shaders::kPbrForwardLiteGlslFs});
    auto r_trans_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "PbrTransparentLitePipe", shaders::kPbrForwardLiteWgsl, "vs_main", "fs_main", "", false, 0x07, 0,
        {fwd_g0_bgl_, fwd_g1_bgl_, fwd_g2_bgl_}, {vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, false, false, true, false, false,
        webgl2_shaders::kPbrForwardLiteGlslVs, webgl2_shaders::kPbrForwardLiteGlslFs});
    auto r_skybox = device.create_pipeline_async(rhi::PipelineDesc{
        "IblSkyboxPipe", shader_source("skybox", shaders::kSkyboxWgsl), "vs_main", "fs_main", "", false, 0x01, 0,
        {fwd_g0_bgl_}, {}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, false, false, false, false, false,
        webgl2_shaders::kSkyboxGlslVs, webgl2_shaders::kSkyboxGlslFs});
    auto r_post = device.create_pipeline_async(rhi::PipelineDesc{
        "PostFxTonemapPipe", shader_source("post_fx", shaders::kPostFxWgsl), "vs_main", "fs_main", "", false, 0x01, 0,
        {post_fx_bgl_}, {}, out_fmt, false, rhi::TextureFormat::Depth32Float, false, false, false, false, false});
    auto r_post_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "PostFxTonemapLitePipe", kPostFxLiteWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {post_fx_bgl_}, {}, out_fmt, false, rhi::TextureFormat::Depth32Float, false, false, false, false, false, false,
        webgl2_shaders::kPostFxLiteGlslVs, webgl2_shaders::kPostFxLiteGlslFs});
    auto r_ui = device.create_pipeline_async(rhi::PipelineDesc{
        "UiMsdfOverlayPipe", shader_source("ui_overlay", shaders::kUiOverlayWgsl), "vs_main", "fs_main", "", false, 0x01, 0,
        {ui_bgl_}, {ui_vlayout}, out_fmt, false, rhi::TextureFormat::Depth32Float, false, false, false, true, false, false,
        webgl2_shaders::kUiOverlayGlslVs, webgl2_shaders::kUiOverlayGlslFs});
    auto r_pick = device.create_pipeline_async(rhi::PipelineDesc{
        "ObjectIdPickPipe", shader_source("object_id_pick", shaders::kObjectIdPickWgsl), "vs_main", "fs_main", "", false, 0x03, 0,
        {depth_g0_bgl_, pick_g1_bgl_}, {vlayout}, rhi::TextureFormat::R32Uint, true,
        rhi::TextureFormat::Depth32Float, true, true, false, false, false, false,
        webgl2_shaders::kObjectIdPickGlslVs, webgl2_shaders::kObjectIdPickGlslFs});
    auto r_gizmo = device.create_pipeline_async(rhi::PipelineDesc{
        "EditorGizmoOverlayPipe", shader_source("editor_gizmo", shaders::kEditorGizmoWgsl), "vs_main", "fs_main", "", false, 0x01, 0,
        {editor_gizmo_bgl_}, {}, out_fmt, false, rhi::TextureFormat::Depth32Float, false, false, false, true, false, false,
        webgl2_shaders::kEditorGizmoGlslVs, webgl2_shaders::kEditorGizmoGlslFs});

    if (!r_cull || !r_cluster || !r_hiz || !r_depth || !r_shadow || !r_fwd || !r_trans || !r_fwd_lite || !r_trans_lite || !r_skybox || !r_post || !r_post_lite || !r_ui || !r_pick || !r_gizmo) {
        return make_error(ErrorCode::InternalError, "failed to create Slang-WGSL Forward+ pipelines");
    }
    cull_pipe_ = *r_cull;
    cluster_light_pipe_ = *r_cluster;
    hiz_pipe_ = *r_hiz;
    depth_prepass_pipe_ = *r_depth;
    shadow_depth_pipe_ = *r_shadow;
    pbr_forward_pipe_ = *r_fwd;
    pbr_transparent_pipe_ = *r_trans;
    pbr_forward_lite_pipe_ = *r_fwd_lite;
    pbr_transparent_lite_pipe_ = *r_trans_lite;
    skybox_pipe_ = *r_skybox;
    post_fx_pipe_ = *r_post;
    post_fx_lite_pipe_ = *r_post_lite;
    ui_overlay_pipe_ = *r_ui;
    pick_pipe_ = *r_pick;
    editor_gizmo_pipe_ = *r_gizmo;
    return {};
}

bool ForwardPlusRenderer::reload_shader(rhi::RhiDevice& device, std::string_view stem, std::string_view wgsl) noexcept {
    // Only the pipelines owned by this renderer can be rebuilt in place; GPU compute systems
    // (particles / swarm / bullets) build their own pipelines during initialize().
    static constexpr std::string_view kSupported[] = {
        "gpu_cull", "cluster_light", "hiz_downsample", "depth_prepass",
        "pbr_forward", "skybox", "post_fx", "ui_overlay", "object_id_pick", "editor_gizmo",
    };
    if (wgsl.empty()) return false;
    bool known = false;
    for (const auto& s : kSupported) {
        if (s == stem) {
            known = true;
            break;
        }
    }
    if (!known) return false;

    const std::string key(stem);
    const auto prev = shader_overrides_.find(key);
    const bool had_prev = (prev != shader_overrides_.end());
    const std::string prev_value = had_prev ? prev->second : std::string();

#if defined(__EMSCRIPTEN__)
    // Dawn's Emscripten pipeline creation resolves through JS promises, so readiness cannot be
    // verified synchronously; accept the override without the rollback check there.
    const bool verify_ready = false;
#else
    const bool verify_ready = true;
#endif

    const uint64_t errors_before = device.uncaptured_error_count();
    shader_overrides_[key] = std::string(wgsl);
    const bool created = create_pipelines(device).has_value();
    // wgpu returns non-null but invalid pipelines for a shader that fails to compile, so the
    // validation-error counter (not the handle) decides whether the reload is usable.
    const bool clean = (device.uncaptured_error_count() == errors_before);
    if (created && clean && (!verify_ready || pipelines_ready(device))) return true;

    // Roll back to the last known-good source so a broken edit cannot wedge the renderer.
    if (had_prev) {
        shader_overrides_[key] = prev_value;
    } else {
        shader_overrides_.erase(key);
    }
    (void)create_pipelines(device);
    return false;
}
void ForwardPlusRenderer::rebuild_surface_pipelines(rhi::RhiDevice& device, rhi::TextureFormat format) noexcept {
    rhi::VertexBufferLayoutDesc ui_vlayout{
        sizeof(UiVertex),
        {
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, pos), 0},
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, is_msdf), 1},
            {rhi::VertexAttribFormat::Float32x2, offsetof(UiVertex, uv), 2},
            {rhi::VertexAttribFormat::Float32x4, offsetof(UiVertex, color), 3},
        },
    };
    auto r_post = device.create_pipeline_async(rhi::PipelineDesc{
        "PostFxTonemapPipe", shaders::kPostFxWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {post_fx_bgl_}, {}, format, false, rhi::TextureFormat::Depth32Float, false, false, false, false, false});
    auto r_post_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "PostFxTonemapLitePipe", kPostFxLiteWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {post_fx_bgl_}, {}, format, false, rhi::TextureFormat::Depth32Float, false, false, false, false, false, false,
        webgl2_shaders::kPostFxLiteGlslVs, webgl2_shaders::kPostFxLiteGlslFs});
    auto r_ui = device.create_pipeline_async(rhi::PipelineDesc{
        "UiMsdfOverlayPipe", shaders::kUiOverlayWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {ui_bgl_}, {ui_vlayout}, format, false, rhi::TextureFormat::Depth32Float, false, false, false, true, false, false,
        webgl2_shaders::kUiOverlayGlslVs, webgl2_shaders::kUiOverlayGlslFs});
    auto r_gizmo = device.create_pipeline_async(rhi::PipelineDesc{
        "EditorGizmoOverlayPipe", shaders::kEditorGizmoWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {editor_gizmo_bgl_}, {}, format, false, rhi::TextureFormat::Depth32Float, false, false, false, true, false, false,
        webgl2_shaders::kEditorGizmoGlslVs, webgl2_shaders::kEditorGizmoGlslFs});
    if (r_post && r_ui && r_gizmo) {
        post_fx_pipe_ = *r_post;
        post_fx_lite_pipe_ = *r_post_lite;
        ui_overlay_pipe_ = *r_ui;
        editor_gizmo_pipe_ = *r_gizmo;
        surface_color_format_ = format;
    }
}

void ForwardPlusRenderer::build_and_render(rhi::RhiDevice& device,
                                           rhi::RenderGraph& graph,
                                           EcsWorld& world,
                                           const TransformSystem& /*transforms*/,
                                           const CameraState& camera,
                                           std::span<const PointLight> lights,
                                           uint32_t width,
                                           uint32_t height) noexcept {
    last_stats_ = RenderFrameStats{};
    const auto& caps = device.capabilities();
    const auto tier = caps.recommended_tier;
    const bool software = caps.is_software_adapter();
    const bool use_lite_path = software || !caps.supports_compute || !caps.supports_storage_buffers || !caps.supports_indirect_draw;
    const bool use_webgl2_data = !caps.supports_storage_buffers;
    const uint32_t cascades = use_lite_path ? 0u : ((tier == rhi::QualityTier::High) ? 4u : (tier == rhi::QualityTier::Medium ? 3u : 2u));
    last_stats_.csm_cascades = cascades;
    last_stats_.gtao_enabled = !use_lite_path && (tier != rhi::QualityTier::Low);
    last_stats_.bloom_enabled = !use_lite_path && (tier != rhi::QualityTier::Low);
    last_stats_.fxaa_enabled = !use_lite_path && scene_fx_.fxaa_enabled;
    last_stats_.taa_enabled = !use_lite_path && scene_fx_.taa_enabled;

    const uint32_t out_w = std::max(1u, width);
    const uint32_t out_h = std::max(1u, height);
    const float scale = caps.resolution_scale();
    const uint32_t scene_w = std::max(1u, static_cast<uint32_t>(std::lround(float(out_w) * scale)));
    const uint32_t scene_h = std::max(1u, static_cast<uint32_t>(std::lround(float(out_h) * scale)));
    last_stats_.scaled_width = scene_w;
    last_stats_.scaled_height = scene_h;
    last_stats_.output_width = out_w;
    last_stats_.output_height = out_h;

    ensure_render_targets(device, out_w, out_h, scene_w, scene_h);
    if (render_to_surface_ && device.has_graphics_device() &&
        device.surface_format() != surface_color_format_) {
        rebuild_surface_pipelines(device, device.surface_format());
    }
    if (device.stats().device_generation != last_device_gen_) {
        last_device_gen_ = device.stats().device_generation;
        (void)device.write_texture_rgba8(ibl_env_tex_, 128, 64, build_procedural_ibl_rgba8(128, 64));
        (void)device.write_texture_rgba8(brdf_lut_tex_, 64, 64, build_brdf_lut_rgba8(64, 64));
        std::vector<uint8_t> white_px(4 * 4 * 4, 255);
        (void)device.write_texture_rgba8(default_white_tex_, 4, 4, white_px);
        (void)device.write_texture_rgba8(msdf_atlas_tex_, 128, 48, build_msdf_font_atlas_rgba8(128, 48));
        bones_dirty_ = true;
    }
    if (bones_dirty_ && !pending_bones_.empty()) {
        if (use_webgl2_data) {
            const uint32_t bone_rows = static_cast<uint32_t>(std::min<size_t>(pending_bones_.size(), 256u));
            (void)device.write_texture_rgba32f(
                gl2_bone_tex_, 4u, bone_rows,
                std::span<const float>(reinterpret_cast<const float*>(pending_bones_.data()),
                                       static_cast<size_t>(bone_rows) * 16u));
        } else {
            (void)device.write_buffer(bone_matrices_buf_, 0, std::as_bytes(std::span{pending_bones_}));
        }
        bones_dirty_ = false;
    }
    (void)flush_uploads(device, 2.0); // Progressive texture/mesh uploads bounded to 2 ms/frame

    const Mat4 view = Mat4::look_at(camera.position, camera.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_zo(camera.fov_y_rad, camera.aspect, camera.z_near, camera.z_far);
    const Mat4 view_proj = proj * view;
    last_view_proj_ = view_proj;

    // Collect renderables reusing preallocated member scratch arrays (zero heap allocations in steady state)
    scratch_instances_.clear();
    scratch_entity_ids_.clear();
    scratch_mesh_ids_.clear();
    scratch_mat_ids_.clear();
    indirect_cmds_.clear();
    scratch_custom_buckets_.clear();
    scratch_transparent_buckets_.clear();
    scratch_opaque_sort_.clear();
    scratch_visible_order_.clear();
    last_stats_.transparent_instances = 0;

    const Vec3 cam_dir = (camera.target - camera.position).normalized();
    // CPU frustum planes for early off-screen instance rejection (saves vertex work & uploads).
    float cull_planes[6][4]{};
    {
        auto plane_row = [&](int r) {
            return std::array<float, 4>{view_proj.m[0 * 4 + r], view_proj.m[1 * 4 + r],
                                        view_proj.m[2 * 4 + r], view_proj.m[3 * 4 + r]};
        };
        const auto r0 = plane_row(0), r1 = plane_row(1), r2 = plane_row(2), r3 = plane_row(3);
        auto set_plane = [&](int i, float a, float b, float c, float d) {
            const float len = std::sqrt(a * a + b * b + c * c);
            const float inv = len > 1e-6f ? 1.0f / len : 1.0f;
            cull_planes[i][0] = a * inv; cull_planes[i][1] = b * inv;
            cull_planes[i][2] = c * inv; cull_planes[i][3] = d * inv;
        };
        set_plane(0, r3[0] + r0[0], r3[1] + r0[1], r3[2] + r0[2], r3[3] + r0[3]);
        set_plane(1, r3[0] - r0[0], r3[1] - r0[1], r3[2] - r0[2], r3[3] - r0[3]);
        set_plane(2, r3[0] + r1[0], r3[1] + r1[1], r3[2] + r1[2], r3[3] + r1[3]);
        set_plane(3, r3[0] - r1[0], r3[1] - r1[1], r3[2] - r1[2], r3[3] - r1[3]);
        set_plane(4, r2[0], r2[1], r2[2], r2[3]);
        set_plane(5, r3[0] - r2[0], r3[1] - r2[1], r3[2] - r2[2], r3[3] - r2[3]);
    }
    uint32_t idx = 0;
    uint32_t primary_mesh_id = 0;
    bool primary_mesh_chosen = false;
    world.each<Transform, MeshRenderer>([&](EntityId id, Transform& t, MeshRenderer& mr) {
        if ((mr.flags & 1u) == 0u || idx >= kMaxInstances) return;
        Mat4 wm = Mat4::from_trs(t.position, t.rotation, t.scale);
        if (const auto* wt = world.try_get<WorldTransform>(id)) {
            wm = wt->matrix;
        }
        const uint32_t mid = (mr.mesh_id < meshes_.size() && meshes_[mr.mesh_id].ready) ? mr.mesh_id : 0u;
        if (!primary_mesh_chosen) {
            primary_mesh_id = mid;
            primary_mesh_chosen = true;
        }
        const float r = meshes_[mid].bound_radius * std::max({t.scale.x, t.scale.y, t.scale.z, 1.0f});
        bool outside_frustum = false;
        for (int p = 0; p < 6; ++p) {
            if (cull_planes[p][0] * t.position.x + cull_planes[p][1] * t.position.y +
                    cull_planes[p][2] * t.position.z + cull_planes[p][3] < -r) {
                outside_frustum = true;
                break;
            }
        }
        if (outside_frustum) {
            ++last_stats_.culled_instances;
            return;
        }

        GpuInstanceInput inst_in;
        inst_in.world_matrix = wm;
        inst_in.bounding_sphere[0] = 0.0f;
        inst_in.bounding_sphere[1] = 0.0f;
        inst_in.bounding_sphere[2] = 0.0f;
        inst_in.bounding_sphere[3] = r;
        float alpha_val = 1.0f;
        if (const auto* rm = world.try_get<RenderMaterial>(id)) {
            inst_in.color_roughness[0] = rm->base_color.x;
            inst_in.color_roughness[1] = rm->base_color.y;
            inst_in.color_roughness[2] = rm->base_color.z;
            inst_in.color_roughness[3] = std::max(0.04f, rm->roughness);
            inst_in.emissive_metal[0] = rm->emissive.x;
            inst_in.emissive_metal[1] = rm->emissive.y;
            inst_in.emissive_metal[2] = rm->emissive.z;
            inst_in.emissive_metal[3] = rm->metallic;
            alpha_val = std::clamp(rm->alpha, 0.0f, 1.0f);
            inst_in.extra_params[0] = alpha_val;
            inst_in.extra_params[1] = static_cast<float>(rm->bone_index);
        }
        scratch_instances_.push_back(inst_in);
        scratch_entity_ids_.push_back(static_cast<uint32_t>(id.to_bits()));
        scratch_mesh_ids_.push_back(mid);
        scratch_mat_ids_.push_back(mr.material_id);

        const Vec3 to_obj = t.position - camera.position;
        if (alpha_val < 0.99f) {
            scratch_transparent_buckets_.push_back(TransparentBucket{
                mid, mr.material_id, idx, meshes_[mid].lods[0].index_count, to_obj.length_sq()});
            ++last_stats_.transparent_instances;
        } else if (Vec3::dot(to_obj, cam_dir) < -10.0f) {
            ++last_stats_.culled_instances;
        } else {
            indirect_cmds_.push_back(rhi::DrawIndexedIndirectCommand{
                meshes_[mid].lods[0].index_count, 1, meshes_[mid].lods[0].first_index, 0, idx});
            ++last_stats_.visible_instances;
            scratch_opaque_sort_.push_back(OpaqueSortItem{to_obj.length_sq(), idx});
        }
        ++idx;
    });

    // Sort transparent buckets back-to-front by distance squared to camera
    if (scratch_transparent_buckets_.size() > 1) {
        std::sort(scratch_transparent_buckets_.begin(), scratch_transparent_buckets_.end(),
                  [](const TransparentBucket& a, const TransparentBucket& b) { return a.dist_sq > b.dist_sq; });
    }

    const uint32_t inst_count = static_cast<uint32_t>(scratch_instances_.size());
    last_inst_count_ = inst_count;
    last_primary_mesh_id_ = primary_mesh_id;
    const auto& primary_mesh = meshes_[primary_mesh_id];
    const uint32_t primary_idx_count = primary_mesh.lods[0].index_count;

    if (inst_count > 0) {
        if (use_webgl2_data) {
            const uint32_t inst_rows = std::min(256u, (inst_count + 15u) / 16u);
            const size_t pad_inst = static_cast<size_t>(inst_rows) * 16u;
            if (scratch_instances_.size() < pad_inst) {
                scratch_instances_.resize(pad_inst);
            }
            (void)device.write_texture_rgba32f(
                gl2_instance_tex_, 128u, inst_rows,
                std::span<const float>(reinterpret_cast<const float*>(scratch_instances_.data()),
                                       pad_inst * 32u));
            scratch_instances_.resize(inst_count);

            const uint32_t id_rows = std::min(32u, (inst_count + 127u) / 128u);
            scratch_gl2_entity_floats_.resize(static_cast<size_t>(id_rows) * 128u, 0.0f);
            for (uint32_t i = 0; i < inst_count && i < id_rows * 128u; ++i) {
                float fbits = 0.0f;
                std::memcpy(&fbits, &scratch_entity_ids_[i], sizeof(float));
                scratch_gl2_entity_floats_[i] = fbits;
            }
            (void)device.write_texture_r32f(gl2_entity_id_tex_, 128u, id_rows, scratch_gl2_entity_floats_);
        } else {
            (void)device.write_buffer(gpu_instance_buf_, 0,
                                      std::as_bytes(std::span{scratch_instances_.data(), inst_count}));
            (void)device.write_buffer(instance_entity_id_buf_, 0,
                                      std::as_bytes(std::span{scratch_entity_ids_.data(), inst_count}));
        }
    }

    // Group non-primary opaque mesh buckets for multi-mesh rendering
    for (uint32_t i = 0; i < inst_count; ++i) {
        if (scratch_mesh_ids_[i] == primary_mesh_id) continue;
        if (scratch_instances_[i].extra_params[0] < 0.99f) continue;
        const uint32_t mid = scratch_mesh_ids_[i];
        const uint32_t ic = meshes_[mid].lods[0].index_count;
        scratch_custom_buckets_.push_back(CustomBucket{mid, scratch_mat_ids_[i], i, 1u, ic});
    }

    // Zero indirect draw args on CPU (no in-shader idx==0 barrier race!)
    rhi::DrawIndexedIndirectCommand zero_cmd{primary_idx_count, 0, primary_mesh.lods[0].first_index, 0, 0};
    (void)device.write_buffer(indirect_buf_, 0, std::as_bytes(std::span{&zero_cmd, 1}));

    // Bypassing GPU culling: build a front-to-back opaque order (better early-Z on software
    // rasterizers) followed by the back-to-front transparent list so both can be drawn with
    // plain non-indirect draws. Software rasterizers & WebGL2 also skip the cull/Hi-Z compute passes.
    const bool use_gpu_cull = gpu_culling_enabled_ && !use_lite_path;
    uint32_t direct_opaque_count = inst_count;
    if (!use_gpu_cull) {
        std::sort(scratch_opaque_sort_.begin(), scratch_opaque_sort_.end(),
                  [](const OpaqueSortItem& a, const OpaqueSortItem& b) { return a.depth_sq < b.depth_sq; });
        direct_opaque_count = static_cast<uint32_t>(scratch_opaque_sort_.size());
        scratch_visible_order_.reserve(direct_opaque_count + scratch_transparent_buckets_.size());
        for (const auto& item : scratch_opaque_sort_) scratch_visible_order_.push_back(item.index);
        for (const auto& tb : scratch_transparent_buckets_) scratch_visible_order_.push_back(tb.instance_idx);
        if (!scratch_visible_order_.empty()) {
            if (use_webgl2_data) {
                const uint32_t vis_count = static_cast<uint32_t>(scratch_visible_order_.size());
                const uint32_t vis_rows = std::min(32u, (vis_count + 127u) / 128u);
                scratch_gl2_visible_floats_.resize(static_cast<size_t>(vis_rows) * 128u, 0.0f);
                for (uint32_t i = 0; i < vis_count && i < vis_rows * 128u; ++i) {
                    scratch_gl2_visible_floats_[i] = static_cast<float>(scratch_visible_order_[i]);
                }
                (void)device.write_texture_r32f(gl2_visible_tex_, 128u, vis_rows, scratch_gl2_visible_floats_);
            } else {
                (void)device.write_buffer(visible_indices_buf_, 0,
                                          std::as_bytes(std::span{scratch_visible_order_.data(), scratch_visible_order_.size()}));
            }
        }
    }
    last_visible_opaque_count_ = direct_opaque_count;

    const bool use_hiz = use_gpu_cull && hiz_valid_ && (hiz_width_ * hiz_height_ <= 640u * 360u);
    last_stats_.hiz_enabled = use_hiz;

    GpuCullUniforms cull_u{};
    extract_frustum_planes(view_proj, cull_u.frustum_planes);
    cull_u.view_proj = view_proj;
    cull_u.instance_count = inst_count;
    cull_u.index_count = primary_idx_count;
    cull_u.hiz_enabled = use_hiz ? 1u : 0u;
    cull_u.hiz_width = hiz_width_;
    cull_u.hiz_height = hiz_height_;
    (void)device.write_buffer(cull_ubo_, 0, std::as_bytes(std::span{&cull_u, 1}));

    GpuDepthPassUniforms dpu{view_proj};
    (void)device.write_buffer(depth_pass_ubo_, 0, std::as_bytes(std::span{&dpu, 1}));

    // Build 4 CSM light-space orthographic projections
    const Vec3 light_dir = scene_fx_.dir_light_dir.normalized();
    const float cascade_radii[4]{12.0f, 30.0f, 75.0f, 180.0f};
    GpuFrameGlobals fg{};
    fg.view_proj = view_proj;
    fg.view_mat = view;
    for (uint32_t c = 0; c < 4; ++c) {
        const float r = cascade_radii[c];
        const Mat4 lview = Mat4::look_at(camera.target + light_dir * (r * 1.5f), camera.target, {0.0f, 1.0f, 0.0f});
        const Mat4 lproj = Mat4::ortho_zo(-r, r, -r, r, 0.1f, r * 4.0f);
        fg.shadow_view_proj[c] = lproj * lview;
        fg.cascade_splits[c] = cascade_radii[c];
        GpuDepthPassUniforms spu{fg.shadow_view_proj[c]};
        (void)device.write_buffer(shadow_pass_ubos_[c], 0, std::as_bytes(std::span{&spu, 1}));
    }

    // Upload point/spot lights in view space + build up to 8 spot shadow matrices
    scratch_lights_.clear();
    const uint32_t lcount = static_cast<uint32_t>(std::min<size_t>(lights.size(), kMaxLights));
    uint32_t spot_shadow_count = 0;
    const Vec3 view_origin = view.transform_point(Vec3{0.0f, 0.0f, 0.0f});
    for (uint32_t i = 0; i < lcount; ++i) {
        const auto& l = lights[i];
        const Vec3 vp = view.transform_point(l.position);
        Vec3 vdir = view.transform_point(l.position + l.direction) - vp;
        if (vdir.length_sq() < 1e-8f) vdir = {0.0f, 0.0f, -1.0f};
        vdir = vdir.normalized();
        bool cast_shadow = false;
        uint32_t shadow_slot = 0;
        if (!software && l.outer_cone_cos > 0.0f && l.cast_shadow && spot_shadow_count < kMaxSpotShadows) {
            shadow_slot = spot_shadow_count++;
            cast_shadow = true;
            const Vec3 wdir = l.direction.length_sq() > 1e-8f ? l.direction.normalized() : Vec3{0.0f, -1.0f, 0.0f};
            const Vec3 up = std::fabs(wdir.y) > 0.99f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
            const Mat4 lview = Mat4::look_at(l.position, l.position + wdir, up);
            const float fov = std::min(2.8f, 2.0f * std::acos(std::clamp(l.outer_cone_cos, 0.05f, 0.9999f)) + 0.06f);
            const Mat4 lproj = Mat4::perspective_zo(fov, 1.0f, 0.1f, std::max(1.0f, l.radius));
            fg.spot_view_proj[shadow_slot] = lproj * lview;
            GpuDepthPassUniforms spu{fg.spot_view_proj[shadow_slot]};
            (void)device.write_buffer(spot_pass_ubos_[shadow_slot], 0, std::as_bytes(std::span{&spu, 1}));
        }
        const float inner = std::max(l.inner_cone_cos, l.outer_cone_cos + 0.001f);
        scratch_lights_.push_back(GpuPointLight{
            {vp.x, vp.y, vp.z, l.radius},
            {l.color.x, l.color.y, l.color.z, l.intensity},
            {vdir.x, vdir.y, vdir.z, l.outer_cone_cos},
            {inner, cast_shadow ? 1.0f : 0.0f, static_cast<float>(shadow_slot), 0.0f},
        });
    }
    (void)view_origin;
    if (!scratch_lights_.empty()) {
        (void)device.write_buffer(lights_buf_, 0, std::as_bytes(std::span{scratch_lights_.data(), lcount}));
    }
    last_stats_.active_lights = lcount;
    last_stats_.shadowed_lights = spot_shadow_count;

    GpuClusterConfig cl_cfg{};
    cl_cfg.grid_dim[0] = 16;
    cl_cfg.grid_dim[1] = 9;
    cl_cfg.grid_dim[2] = 24;
    cl_cfg.grid_dim[3] = lcount;
    cl_cfg.z_near = camera.z_near;
    cl_cfg.z_far = camera.z_far;
    (void)device.write_buffer(cluster_ubo_, 0, std::as_bytes(std::span{&cl_cfg, 1}));

    fg.camera_pos_time[0] = camera.position.x;
    fg.camera_pos_time[1] = camera.position.y;
    fg.camera_pos_time[2] = camera.position.z;
    fg.camera_pos_time[3] = scene_fx_.time_sec;
    fg.light_dir_int[0] = light_dir.x;
    fg.light_dir_int[1] = light_dir.y;
    fg.light_dir_int[2] = light_dir.z;
    fg.light_dir_int[3] = scene_fx_.dir_light_intensity;
    fg.light_color[0] = scene_fx_.dir_light_color.x;
    fg.light_color[1] = scene_fx_.dir_light_color.y;
    fg.light_color[2] = scene_fx_.dir_light_color.z;
    fg.light_color[3] = software ? 0.0f : scene_fx_.ibl_strength;
    fg.screen_cluster[0] = scene_w;
    fg.screen_cluster[1] = scene_h;
    fg.screen_cluster[2] = static_cast<uint32_t>(scene_fx_.debug_view);
    fg.screen_cluster[3] = cascades;
    fg.clip_near_far[0] = camera.z_near;
    fg.clip_near_far[1] = camera.z_far;
    fg.clip_near_far[2] = software ? 0.0f : 1.0f;
    fg.clip_near_far[3] = 0.0025f;
    (void)device.write_buffer(frame_ubo_, 0, std::as_bytes(std::span{&fg, 1}));

    const uint32_t primary_mat_id = (!scratch_mat_ids_.empty() && scratch_mat_ids_[0] < materials_.size())
                                        ? scratch_mat_ids_[0]
                                        : 0u;
    const MaterialDesc& active_mat = materials_[primary_mat_id];
    auto tex_alive = [&](uint32_t tex_id) {
        return tex_id > 0 && tex_id < textures_.size() && textures_[tex_id].tex;
    };
    auto fill_material_params = [&](const MaterialDesc& md, GpuMaterialParams& out) {
        out = GpuMaterialParams{};
        std::memcpy(out.base_color_factor, md.base_color, sizeof(out.base_color_factor));
        out.pbr_params[0] = md.roughness;
        out.pbr_params[1] = md.metallic;
        out.pbr_params[2] = md.ao;
        out.pbr_params[3] = tex_alive(md.albedo_tex_id) ? 1.0f : 0.0f;
        out.tex_flags[0] = tex_alive(md.albedo_tex_id) ? 1.0f : 0.0f;
        out.tex_flags[1] = tex_alive(md.normal_tex_id) ? 1.0f : 0.0f;
        out.tex_flags[2] = tex_alive(md.metallic_roughness_tex_id) ? 1.0f : 0.0f;
        out.tex_flags[3] = tex_alive(md.ao_tex_id) ? 1.0f : 0.0f;
        out.normal_scale_pad[0] = md.normal_scale;
    };
    GpuMaterialParams mp{};
    fill_material_params(active_mat, mp);
    (void)device.write_buffer(mat_ubo_, 0, std::as_bytes(std::span{&mp, 1}));
    const bool has_tex = tex_alive(active_mat.albedo_tex_id);
    const rhi::RhiBindGroupHandle active_mat_bg =
        (primary_mat_id < material_bgs_.size() && material_bgs_[primary_mat_id])
            ? material_bgs_[primary_mat_id]
            : (has_tex ? textures_[active_mat.albedo_tex_id].mat_bg : fwd_g1_default_bg_);

    GpuHizUniforms hizu{scene_w, scene_h, hiz_width_, hiz_height_};
    (void)device.write_buffer(hiz_ubo_, 0, std::as_bytes(std::span{&hizu, 1}));

    GpuPostFxUniforms pfu{};
    pfu.width = scene_w;
    pfu.height = scene_h;
    pfu.gtao_strength = last_stats_.gtao_enabled ? 0.65f : 0.0f;
    pfu.bloom_intensity = last_stats_.bloom_enabled ? scene_fx_.bloom_intensity : 0.0f;
    pfu.exposure = scene_fx_.exposure;
    pfu.z_near = camera.z_near;
    pfu.z_far = camera.z_far;
    pfu.ssr_strength = software ? 0.0f : scene_fx_.ssr_strength;
    pfu.chromatic_aberration = scene_fx_.chromatic_aberration;
    pfu.shockwave_strength = scene_fx_.shockwave_strength;
    pfu.shockwave_radius = scene_fx_.shockwave_radius;
    pfu.debug_view = static_cast<uint32_t>(scene_fx_.debug_view);
    pfu.shockwave_center_time[0] = scene_fx_.shockwave_uv[0];
    pfu.shockwave_center_time[1] = scene_fx_.shockwave_uv[1];
    pfu.shockwave_center_time[2] = scene_fx_.time_sec;
    pfu.aa_params[0] = (last_stats_.taa_enabled && taa_history_valid_)
                           ? std::clamp(scene_fx_.taa_blend, 0.0f, 0.95f)
                           : 0.0f;
    pfu.aa_params[1] = last_stats_.fxaa_enabled ? 1.0f : 0.0f;
    pfu.aa_params[2] = last_stats_.taa_enabled ? 1.0f : 0.0f;
    (void)device.write_buffer(post_fx_ubo_, 0, std::as_bytes(std::span{&pfu, 1}));

    // Upload newly rasterized TTF/CJK glyphs into the UI font atlas before drawing text.
    if (ui_font_ttf_active_ && ui_font_atlas_dirty_ && device.is_texture_alive(msdf_atlas_tex_)) {
        (void)device.write_texture_rgba8(msdf_atlas_tex_, ui_font_atlas_.width(), ui_font_atlas_.height(),
                                         ui_font_atlas_.rgba8());
        ui_font_atlas_dirty_ = false;
    }

    // Build 2D/MSDF UI vertex/index buffers if any UI quads queued
    scratch_ui_verts_.clear();
    scratch_ui_indices_.clear();
    const uint32_t ui_quad_count = static_cast<uint32_t>(std::min<size_t>(queued_ui_quads_.size(), 1024));
    if (ui_quad_count > 0) {
        GpuUiUniforms uiu{float(out_w), float(out_h), 4.0f, 0.0f};
        (void)device.write_buffer(ui_ubo_, 0, std::as_bytes(std::span{&uiu, 1}));
        for (uint32_t q = 0; q < ui_quad_count; ++q) {
            const auto& c = queued_ui_quads_[q];
            const uint32_t base = static_cast<uint32_t>(scratch_ui_verts_.size());
            const float mflag = static_cast<float>(c.text_mode);
            scratch_ui_verts_.push_back({{c.x, c.y}, mflag, {c.u0, c.v0}, {c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]}});
            scratch_ui_verts_.push_back({{c.x + c.w, c.y}, mflag, {c.u1, c.v0}, {c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]}});
            scratch_ui_verts_.push_back({{c.x + c.w, c.y + c.h}, mflag, {c.u1, c.v1}, {c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]}});
            scratch_ui_verts_.push_back({{c.x, c.y + c.h}, mflag, {c.u0, c.v1}, {c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]}});
            scratch_ui_indices_.push_back(base + 0);
            scratch_ui_indices_.push_back(base + 1);
            scratch_ui_indices_.push_back(base + 2);
            scratch_ui_indices_.push_back(base + 2);
            scratch_ui_indices_.push_back(base + 3);
            scratch_ui_indices_.push_back(base + 0);
        }
        (void)device.write_buffer(ui_vb_, 0, std::as_bytes(std::span{scratch_ui_verts_.data(), scratch_ui_verts_.size()}));
        (void)device.write_buffer(ui_ib_, 0, std::as_bytes(std::span{scratch_ui_indices_.data(), scratch_ui_indices_.size()}));
    }
    last_stats_.ui_quads_drawn = ui_quad_count;
    queued_ui_quads_.clear();

    // Camera basis for HDR billboard overlays (GPU particles & bullets)
    const Vec3 cam_fwd = (camera.target - camera.position).normalized();
    Vec3 cam_right = Vec3::cross(cam_fwd, Vec3{0.0f, 1.0f, 0.0f});
    if (cam_right.length_sq() < 1e-6f) cam_right = {1.0f, 0.0f, 0.0f};
    cam_right = cam_right.normalized();
    const Vec3 cam_up = Vec3::cross(cam_right, cam_fwd).normalized();

    // Build & execute declarative RenderGraph
    graph.reset();
    const auto rg_cull = graph.create_transient_texture({"IndirectCullBuffer", 1, 1, rhi::TextureFormat::R32Uint});
    const auto rg_depth = graph.create_transient_texture({"DepthPrepassTex", scene_w, scene_h, rhi::TextureFormat::Depth32Float});
    const auto rg_hiz = graph.create_transient_texture({"HiZPyramid", hiz_width_, hiz_height_, rhi::TextureFormat::R32Float});
    const auto rg_cluster = graph.create_transient_texture({"LightClusterGrid", 16, 9, rhi::TextureFormat::R32Uint});
    const auto rg_shadow = graph.create_transient_texture({"CsmShadowAtlas", kShadowAtlasSize, kShadowAtlasSize, rhi::TextureFormat::Depth32Float});
    const auto rg_spot_shadow = graph.create_transient_texture({"SpotShadowAtlas", kSpotShadowAtlasSize, kSpotShadowAtlasSize, rhi::TextureFormat::Depth32Float});
    const auto rg_hdr = graph.create_transient_texture({"HdrSceneColor", scene_w, scene_h, rhi::TextureFormat::RGBA16Float});
    const auto rg_bb = graph.import_backbuffer("SwapchainBackbuffer", out_w, out_h);

    graph.add_pass("GpuFrustumOcclusionCull", {}, {rg_cull}, [&] {
        if (use_gpu_cull && inst_count > 0) {
            const uint32_t groups = std::max(1u, (inst_count + 63u) / 64u);
            (void)device.submit_compute_pass(cull_pipe_, std::array{cull_bg_}, groups, 1, 1);
        }
    });

    graph.add_pass("DepthPrePass", {rg_cull}, {rg_depth}, [&] {
        // Software / WebGL2 fallback clears/writes depth in the lite PBR pass instead (one geometry pass).
        if (use_lite_path) return;
        rhi::RenderPassSubmitDesc rpd;
        rpd.pipeline = depth_prepass_pipe_;
        rpd.bind_groups = {depth_g0_bg_, depth_g1_bg_};
        rpd.vertex_buffer = primary_mesh.vb;
        rpd.index_buffer = primary_mesh.ib;
        if (inst_count > 0) {
            if (use_gpu_cull) rpd.indirect_buffer = indirect_buf_;
            else { rpd.index_count = primary_idx_count; rpd.instance_count = direct_opaque_count; }
        }
        rpd.depth_target = depth_tex_;
        rpd.depth_only = true;
        rpd.clear_depth = true;
        (void)device.submit_render_pass(rpd);
    });

    graph.add_pass("HiZDownsample", {rg_depth}, {rg_hiz}, [&] {
        if (use_gpu_cull && hiz_bg_ && (hiz_width_ * hiz_height_ <= 640u * 360u)) {
            const uint32_t gx = std::max(1u, (hiz_width_ + 7u) / 8u);
            const uint32_t gy = std::max(1u, (hiz_height_ + 7u) / 8u);
            (void)device.submit_compute_pass(hiz_pipe_, std::array{hiz_bg_}, gx, gy, 1);
            hiz_valid_ = true;
        }
    });

    graph.add_pass("ClusterLightCulling", {rg_depth}, {rg_cluster}, [&] {
        if (!use_lite_path) {
            (void)device.submit_compute_pass(cluster_light_pipe_, std::array{cluster_bg_}, 4, 3, 6);
        }
    });

    graph.add_pass("ShadowCascadesCSM", {rg_cull}, {rg_shadow}, [&] {
        for (uint32_t c = 0; c < cascades; ++c) {
            rhi::RenderPassSubmitDesc spd;
            spd.pipeline = shadow_depth_pipe_;
            spd.bind_groups = {shadow_g0_bgs_[c], depth_g1_bg_};
            spd.vertex_buffer = primary_mesh.vb;
            spd.index_buffer = primary_mesh.ib;
            if (inst_count > 0) {
                if (use_gpu_cull) spd.indirect_buffer = indirect_buf_;
                else { spd.index_count = primary_idx_count; spd.instance_count = inst_count; }
            }
            spd.depth_target = shadow_atlas_;
            spd.depth_only = true;
            spd.clear_depth = (c == 0u);
            spd.viewport_x = (c & 1u) * kShadowTileSize;
            spd.viewport_y = (c >> 1u) * kShadowTileSize;
            spd.viewport_width = kShadowTileSize;
            spd.viewport_height = kShadowTileSize;
            (void)device.submit_render_pass(spd);
        }
    });

    if (spot_shadow_count > 0) {
        graph.add_pass("SpotShadowPasses", {rg_cull}, {rg_spot_shadow}, [&] {
            for (uint32_t s = 0; s < spot_shadow_count; ++s) {
                rhi::RenderPassSubmitDesc spd;
                spd.pipeline = shadow_depth_pipe_;
                spd.bind_groups = {spot_g0_bgs_[s], depth_g1_bg_};
                spd.vertex_buffer = primary_mesh.vb;
                spd.index_buffer = primary_mesh.ib;
                if (inst_count > 0) {
                    if (use_gpu_cull) spd.indirect_buffer = indirect_buf_;
                    else { spd.index_count = primary_idx_count; spd.instance_count = inst_count; }
                }
                spd.depth_target = spot_shadow_atlas_;
                spd.depth_only = true;
                spd.clear_depth = (s == 0u);
                spd.viewport_x = (s & 3u) * kSpotShadowTileSize;
                spd.viewport_y = (s >> 2u) * kSpotShadowTileSize;
                spd.viewport_width = kSpotShadowTileSize;
                spd.viewport_height = kSpotShadowTileSize;
                (void)device.submit_render_pass(spd);
            }
        });
    }

    const rhi::RhiBindGroupHandle active_g2_bg = use_webgl2_data ? gl2_fwd_g2_bg_ : fwd_g2_bg_;

    graph.add_pass("PbrIblForwardPlus", {rg_depth, rg_cull, rg_cluster, rg_shadow, rg_spot_shadow}, {rg_hdr}, [&] {
        // Optional procedural sky / background fills (and clears) the HDR target before any geometry.
        bool bg_prefilled = false;
        if (hdr_background_cb_) {
            bg_prefilled = hdr_background_cb_(device, hdr_color_, scene_w, scene_h);
        }
        rhi::RenderPassSubmitDesc rpd;
        const bool use_lite = use_lite_path && pbr_forward_lite_pipe_;
        rpd.pipeline = use_lite ? pbr_forward_lite_pipe_ : pbr_forward_pipe_;
        rpd.bind_groups = {fwd_g0_bg_, active_mat_bg, active_g2_bg};
        rpd.vertex_buffer = primary_mesh.vb;
        rpd.index_buffer = primary_mesh.ib;
        if (inst_count > 0) {
            if (use_gpu_cull) rpd.indirect_buffer = indirect_buf_;
            else { rpd.index_count = primary_idx_count; rpd.instance_count = direct_opaque_count; }
        }
        rpd.color_target = hdr_color_;
        rpd.depth_target = depth_tex_;
        rpd.clear_color = !bg_prefilled;
        std::memcpy(rpd.clear_rgba, scene_fx_.clear_rgba, sizeof(rpd.clear_rgba));
        rpd.clear_depth = use_lite_path; // lite pass has no depth prepass and writes depth itself
        (void)device.submit_render_pass(rpd);

        // Draw additional registered .mesh opaque buckets
        for (const auto& b : scratch_custom_buckets_) {
            rhi::RenderPassSubmitDesc brpd;
            brpd.pipeline = use_lite ? pbr_forward_lite_pipe_ : pbr_forward_pipe_;
            const rhi::RhiBindGroupHandle mbg =
                (b.material_id < material_bgs_.size() && material_bgs_[b.material_id])
                    ? material_bgs_[b.material_id]
                    : active_mat_bg;
            if (b.material_id < materials_.size()) {
                GpuMaterialParams bmp{};
                fill_material_params(materials_[b.material_id], bmp);
                (void)device.write_buffer(mat_ubo_, 0, std::as_bytes(std::span{&bmp, 1}));
            }
            brpd.bind_groups = {fwd_g0_bg_, mbg, active_g2_bg};
            brpd.vertex_buffer = meshes_[b.mesh_id].vb;
            brpd.index_buffer = meshes_[b.mesh_id].ib;
            brpd.index_count = b.index_count;
            brpd.instance_count = b.instance_count;
            brpd.first_instance = kMaxInstances + b.first_instance;
            brpd.color_target = hdr_color_;
            brpd.depth_target = depth_tex_;
            brpd.clear_color = false;
            brpd.clear_depth = false;
            (void)device.submit_render_pass(brpd);
        }

        // Optional equirectangular IBL Skybox pass (renders at far plane depth = 1.0)
        if (scene_fx_.skybox_enabled && skybox_pipe_) {
            rhi::RenderPassSubmitDesc skyd;
            skyd.pipeline = skybox_pipe_;
            skyd.bind_groups = {fwd_g0_bg_};
            skyd.index_count = 3;
            skyd.instance_count = 1;
            skyd.color_target = hdr_color_;
            skyd.depth_target = depth_tex_;
            skyd.clear_color = false;
            skyd.clear_depth = false;
            (void)device.submit_render_pass(skyd);
        }

        // Back-to-front sorted alpha-blended transparent PBR meshes (depth-read, no depth-write)
        const uint32_t transp_count = static_cast<uint32_t>(scratch_transparent_buckets_.size());
        bool batch_transparent = use_lite_path && pbr_transparent_lite_pipe_ && transp_count > 0 &&
                                 (direct_opaque_count + transp_count <= kMaxInstances);
        if (batch_transparent) {
            const auto& first = scratch_transparent_buckets_.front();
            for (const auto& tb : scratch_transparent_buckets_) {
                if (tb.mesh_id != first.mesh_id || tb.material_id != first.material_id) {
                    batch_transparent = false;
                    break;
                }
            }
        }
        if (batch_transparent) {
            const auto& first = scratch_transparent_buckets_.front();
            rhi::RenderPassSubmitDesc trpd;
            trpd.pipeline = pbr_transparent_lite_pipe_;
            const rhi::RhiBindGroupHandle mbg =
                (first.material_id < material_bgs_.size() && material_bgs_[first.material_id])
                    ? material_bgs_[first.material_id]
                    : active_mat_bg;
            trpd.bind_groups = {fwd_g0_bg_, mbg, active_g2_bg};
            trpd.vertex_buffer = meshes_[first.mesh_id].vb;
            trpd.index_buffer = meshes_[first.mesh_id].ib;
            trpd.index_count = first.index_count;
            trpd.instance_count = transp_count;
            trpd.first_instance = direct_opaque_count;
            trpd.color_target = hdr_color_;
            trpd.depth_target = depth_tex_;
            trpd.clear_color = false;
            trpd.clear_depth = false;
            (void)device.submit_render_pass(trpd);
        } else {
        for (const auto& tb : scratch_transparent_buckets_) {
            rhi::RenderPassSubmitDesc trpd;
            trpd.pipeline = (use_lite_path && pbr_transparent_lite_pipe_) ? pbr_transparent_lite_pipe_ : pbr_transparent_pipe_;
            const rhi::RhiBindGroupHandle mbg =
                (tb.material_id < material_bgs_.size() && material_bgs_[tb.material_id])
                    ? material_bgs_[tb.material_id]
                    : active_mat_bg;
            trpd.bind_groups = {fwd_g0_bg_, mbg, active_g2_bg};
            trpd.vertex_buffer = meshes_[tb.mesh_id].vb;
            trpd.index_buffer = meshes_[tb.mesh_id].ib;
            trpd.index_count = tb.index_count;
            trpd.instance_count = 1u;
            trpd.first_instance = kMaxInstances + tb.instance_idx;
            trpd.color_target = hdr_color_;
            trpd.depth_target = depth_tex_;
            trpd.clear_color = false;
            trpd.clear_depth = false;
            (void)device.submit_render_pass(trpd);
        }
        }

        // GPU Compute Swarm, Particles, and Bullet-Hell HDR overlay (reflected by SSR & bloomed by PostFX!)
        if (hdr_overlay_cb_) {
            hdr_overlay_cb_(device, hdr_color_, depth_tex_, view_proj, cam_right, cam_up);
        }
    });

    graph.add_pass("PostFxTonemap", {rg_hdr, rg_depth, rg_hiz}, {rg_bb}, [&] {
        rhi::RenderPassSubmitDesc ppd;
        ppd.pipeline = (use_lite_path && post_fx_lite_pipe_) ? post_fx_lite_pipe_ : post_fx_pipe_;
        ppd.bind_groups = {post_fx_bg_};
        ppd.index_count = 3;
        ppd.instance_count = 1;
        ppd.color_target = render_to_surface_ ? rhi::RhiTextureHandle{} : offscreen_color_;
        ppd.clear_color = true;
        (void)device.submit_render_pass(ppd);

        if (editor_gizmo_.enabled && editor_gizmo_bg_ && editor_gizmo_pipe_) {
            GpuEditorGizmoUniforms gu{};
            gu.camera_pos[0] = camera.position.x;
            gu.camera_pos[1] = camera.position.y;
            gu.camera_pos[2] = camera.position.z;
            gu.camera_forward[0] = cam_fwd.x;
            gu.camera_forward[1] = cam_fwd.y;
            gu.camera_forward[2] = cam_fwd.z;
            gu.camera_forward[3] = std::tan(camera.fov_y_rad * 0.5f);
            gu.camera_right[0] = cam_right.x;
            gu.camera_right[1] = cam_right.y;
            gu.camera_right[2] = cam_right.z;
            gu.camera_right[3] = static_cast<float>(out_w) / static_cast<float>(std::max(1u, out_h));
            gu.camera_up[0] = cam_up.x;
            gu.camera_up[1] = cam_up.y;
            gu.camera_up[2] = cam_up.z;
            gu.camera_up[3] = editor_gizmo_.grid_enabled ? 1.0f : 0.0f;
            gu.selected_origin[0] = editor_gizmo_.selected_origin.x;
            gu.selected_origin[1] = editor_gizmo_.selected_origin.y;
            gu.selected_origin[2] = editor_gizmo_.selected_origin.z;
            gu.selected_origin[3] = editor_gizmo_.has_selection ? 1.0f : 0.0f;
            gu.selected_scale[0] = editor_gizmo_.selected_scale.x;
            gu.selected_scale[1] = editor_gizmo_.selected_scale.y;
            gu.selected_scale[2] = editor_gizmo_.selected_scale.z;
            gu.selected_scale[3] = editor_gizmo_.outline_enabled ? 1.0f : 0.0f;
            gu.gizmo_params[0] = static_cast<float>(editor_gizmo_.mode);
            gu.gizmo_params[1] = static_cast<float>(editor_gizmo_.active_axis);
            gu.gizmo_params[2] = static_cast<float>(out_w);
            gu.gizmo_params[3] = static_cast<float>(out_h);
            gu.selected_entity_bits = editor_gizmo_.selected_entity_bits;
            gu.grid_enabled = editor_gizmo_.grid_enabled ? 1u : 0u;
            gu.outline_enabled = (editor_gizmo_.outline_enabled && editor_gizmo_.has_selection) ? 1u : 0u;
            (void)device.write_buffer(editor_gizmo_ubo_, 0, std::as_bytes(std::span{&gu, 1}));
            rhi::RenderPassSubmitDesc gpd;
            gpd.pipeline = editor_gizmo_pipe_;
            gpd.bind_groups = {editor_gizmo_bg_};
            gpd.index_count = 3;
            gpd.instance_count = 1;
            gpd.color_target = render_to_surface_ ? rhi::RhiTextureHandle{} : offscreen_color_;
            gpd.clear_color = false;
            gpd.clear_depth = false;
            (void)device.submit_render_pass(gpd);
        }

        if (ui_quad_count > 0) {
            rhi::RenderPassSubmitDesc upd;
            upd.pipeline = ui_overlay_pipe_;
            upd.bind_groups = {ui_bg_};
            upd.vertex_buffer = ui_vb_;
            upd.index_buffer = ui_ib_;
            upd.index_count = ui_quad_count * 6u;
            upd.instance_count = 1;
            upd.color_target = render_to_surface_ ? rhi::RhiTextureHandle{} : offscreen_color_;
            upd.clear_color = false;
            (void)device.submit_render_pass(upd);
        }
    });

    const auto compiled = graph.compile(device);
    graph.execute(compiled);
    if (!use_lite_path && last_stats_.taa_enabled && taa_history_tex_ && hdr_color_) {
        if (device.copy_texture(taa_history_tex_, hdr_color_).has_value()) {
            taa_history_valid_ = true;
        }
    }

    last_stats_.executed_passes = static_cast<uint32_t>(compiled.execution_order.size());
    last_stats_.culled_passes = compiled.culled_passes;
    last_stats_.gpu_executed = device.has_graphics_device();
}

void ForwardPlusRenderer::submit_pick_pass(rhi::RhiDevice& device) noexcept {
    if (!device.has_graphics_device() || !device.is_texture_alive(pick_tex_) ||
        scene_width_ == 0 || scene_height_ == 0 || last_primary_mesh_id_ >= meshes_.size()) {
        return;
    }
    const auto& caps = device.capabilities();
    const auto& primary_mesh = meshes_[last_primary_mesh_id_];
    rhi::RenderPassSubmitDesc rpd;
    rpd.pipeline = pick_pipe_;
    rpd.bind_groups = {depth_g0_bg_, caps.supports_storage_buffers ? pick_g1_bg_ : gl2_pick_g1_bg_};
    rpd.vertex_buffer = primary_mesh.vb;
    rpd.index_buffer = primary_mesh.ib;
    if (last_inst_count_ > 0) {
        if (caps.supports_indirect_draw && caps.supports_compute) {
            rpd.indirect_buffer = indirect_buf_;
        } else {
            rpd.index_count = primary_mesh.lods[0].index_count;
            rpd.instance_count = last_visible_opaque_count_;
        }
    }
    rpd.color_target = pick_tex_;
    rpd.depth_target = depth_tex_;
    rpd.clear_color = true;
    rpd.clear_rgba[0] = 0.0f;
    rpd.clear_rgba[1] = 0.0f;
    rpd.clear_rgba[2] = 0.0f;
    rpd.clear_rgba[3] = 0.0f;
    rpd.clear_depth = true;
    (void)device.submit_render_pass(rpd);
}

EntityId ForwardPlusRenderer::pick_entity_at(rhi::RhiDevice& device, uint32_t px, uint32_t py) noexcept {
    if (!device.has_graphics_device() || !device.is_texture_alive(pick_tex_) ||
        scene_width_ == 0 || scene_height_ == 0) {
        return EntityId::null();
    }
    const uint32_t cx = std::min(px, scene_width_ - 1u);
    const uint32_t cy = std::min(py, scene_height_ - 1u);
    submit_pick_pass(device);
    auto bytes = device.readback_texture_region(pick_tex_, cx, cy, 1u, 1u, 4u);
    if (!bytes || bytes->size() < 4u) return EntityId::null();
    uint32_t bits = 0;
    std::memcpy(&bits, bytes->data(), sizeof(bits));
    return EntityId::from_bits(bits);
}

std::vector<EntityId> ForwardPlusRenderer::pick_entities_rect(rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                                              uint32_t width, uint32_t height) noexcept {
    std::vector<EntityId> out;
    if (!device.has_graphics_device() || !device.is_texture_alive(pick_tex_) ||
        scene_width_ == 0 || scene_height_ == 0 || width == 0 || height == 0 ||
        x >= scene_width_ || y >= scene_height_) {
        return out;
    }
    const uint32_t rw = std::min(width, scene_width_ - x);
    const uint32_t rh = std::min(height, scene_height_ - y);
    submit_pick_pass(device);
    constexpr uint32_t kMaxTile = 512u;
    std::vector<uint32_t> seen;
    for (uint32_t ty = 0; ty < rh; ty += kMaxTile) {
        const uint32_t th = std::min(kMaxTile, rh - ty);
        for (uint32_t tx = 0; tx < rw; tx += kMaxTile) {
            const uint32_t tw = std::min(kMaxTile, rw - tx);
            auto bytes = device.readback_texture_region(pick_tex_, x + tx, y + ty, tw, th, 4u);
            if (!bytes) continue;
            const size_t count = static_cast<size_t>(tw) * th;
            for (size_t i = 0; i < count; ++i) {
                const size_t off = i * 4u;
                if (off + 4u > bytes->size()) break;
                uint32_t bits = 0;
                std::memcpy(&bits, bytes->data() + off, sizeof(bits));
                if (bits == 0) continue;
                if (std::find(seen.begin(), seen.end(), bits) != seen.end()) continue;
                seen.push_back(bits);
                out.push_back(EntityId::from_bits(bits));
            }
        }
    }
    return out;
}

} // namespace moonlite::render
