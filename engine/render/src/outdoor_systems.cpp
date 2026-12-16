#include "moonlite/render/outdoor_systems.hpp"
#include "moonlite/render/generated_shaders.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>

namespace moonlite::render {

namespace {

constexpr float kPi = 3.14159265359f;

struct alignas(16) TerrainUniformsGpu {
    Mat4 view_proj{Mat4::identity()};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float sun_dir_int[4]{0.4f, 0.85f, 0.34f, 3.2f};
    float sun_color[4]{1.0f, 0.96f, 0.88f, 0.0f};
    float fog_color[4]{0.56f, 0.76f, 0.96f, 0.0014f};
    float map_params[4]{1024.0f, 256.0f, 16.0f, 1.0f};
};
static_assert(sizeof(TerrainUniformsGpu) == 144);

struct alignas(16) WaterUniformsGpu {
    Mat4 view_proj{Mat4::identity()};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float sun_dir_int[4]{0.4f, 0.85f, 0.34f, 3.2f};
    float sun_color[4]{1.0f, 0.96f, 0.88f, 0.0f};
    float wind_params[4]{0.85f, 0.52f, 1.0f, 1024.0f};
    float map_fog[4]{0.56f, 0.76f, 0.96f, 256.0f};
    float wake_points[8][4]{};
};
static_assert(sizeof(WaterUniformsGpu) == 272);

struct alignas(16) FoliageCullUniformsGpu {
    float frustum_planes[6][4]{};
    float cull_cam_pos_dist[4]{0.0f, 0.0f, 0.0f, 180.0f};
    float player_pos_radius[4]{0.0f, 0.0f, 0.0f, 5.5f};
    float wind_time[4]{0.85f, 0.52f, 1.0f, 0.0f};
    uint32_t counts[4]{0, 0, 38, 0};
};
static_assert(sizeof(FoliageCullUniformsGpu) == 160);

struct alignas(16) FoliageRenderUniformsGpu {
    Mat4 view_proj{Mat4::identity()};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float sun_dir_int[4]{0.4f, 0.85f, 0.34f, 3.2f};
    float sun_color[4]{1.0f, 0.96f, 0.88f, 1.0f};
    float wind_fog[4]{0.85f, 0.52f, 0.0014f, 0.0f};
    float fog_color[4]{0.56f, 0.76f, 0.96f, 1.0f};
};
static_assert(sizeof(FoliageRenderUniformsGpu) == 144);

struct alignas(16) FoliageInstanceGpu {
    float pos_scale[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float rot_tint[4]{0.0f, 0.0f, 1.0f, 0.5f};
};
static_assert(sizeof(FoliageInstanceGpu) == 32);

struct alignas(16) AtmosphereUniformsGpu {
    Mat4 inv_view_proj{Mat4::identity()};
    float camera_pos_time[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float sun_dir_int[4]{0.4f, 0.85f, 0.34f, 3.2f};
    float sun_color[4]{1.0f, 0.96f, 0.88f, 11.5f};
    float cloud_params[4]{78.0f, 158.0f, 1.0f, 0.52f};
    float screen_params[4]{1280.0f, 720.0f, 0.2f, 1200.0f};
};
static_assert(sizeof(AtmosphereUniformsGpu) == 144);

struct alignas(16) ClothSimUniformsGpu {
    float anchor_left[4]{0.0f, 0.0f, 0.0f, 0.016f};
    float anchor_right[4]{0.0f, 0.0f, 0.0f, 0.96f};
    float wind_vel[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float cloth_params[4]{6.0f, 16.0f, 0.14f, 0.20f};
};
static_assert(sizeof(ClothSimUniformsGpu) == 64);

struct alignas(16) ClothRenderUniformsGpu {
    Mat4 view_proj{Mat4::identity()};
    float sun_dir_int[4]{0.4f, 0.85f, 0.34f, 3.2f};
    float sun_color[4]{1.0f, 0.96f, 0.88f, 6.0f};
    float base_color[4]{0.86f, 0.16f, 0.18f, 16.0f};
    float trim_color[4]{1.0f, 0.82f, 0.32f, 0.0f};
};
static_assert(sizeof(ClothRenderUniformsGpu) == 128);

struct alignas(16) ClothNodeGpu {
    float pos_inv_mass[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float prev_pos_pad[4]{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(ClothNodeGpu) == 32);

struct GrassVertex {
    float pos[3];
    float nrm[3];
};
static_assert(sizeof(GrassVertex) == 24);

void extract_frustum_planes(const Mat4& vp, float out[6][4]) noexcept {
    // Column-major matrix rows
    auto row = [&](int r) {
        return std::array<float, 4>{vp.m[0 * 4 + r], vp.m[1 * 4 + r], vp.m[2 * 4 + r], vp.m[3 * 4 + r]};
    };
    const auto r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
    auto set_p = [&](int i, float a, float b, float c, float d) {
        const float len = std::sqrt(a * a + b * b + c * c);
        const float inv = len > 1e-6f ? 1.0f / len : 1.0f;
        out[i][0] = a * inv;
        out[i][1] = b * inv;
        out[i][2] = c * inv;
        out[i][3] = d * inv;
    };
    set_p(0, r3[0] + r0[0], r3[1] + r0[1], r3[2] + r0[2], r3[3] + r0[3]); // Left
    set_p(1, r3[0] - r0[0], r3[1] - r0[1], r3[2] - r0[2], r3[3] - r0[3]); // Right
    set_p(2, r3[0] + r1[0], r3[1] + r1[1], r3[2] + r1[2], r3[3] + r1[3]); // Bottom
    set_p(3, r3[0] - r1[0], r3[1] - r1[1], r3[2] - r1[2], r3[3] - r1[3]); // Top
    set_p(4, r2[0],         r2[1],         r2[2],         r2[3]);         // Near (0..1)
    set_p(5, r3[0] - r2[0], r3[1] - r2[1], r3[2] - r2[2], r3[3] - r2[3]); // Far
}

Mat4 invert_mat4(const Mat4& mat) noexcept {
    float a[4][8]{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            a[row][col] = mat.m[col * 4 + row];
        }
        a[col][col + 4] = 1.0f;
    }
    for (int i = 0; i < 4; ++i) {
        int pivot = i;
        float max_v = std::fabs(a[i][i]);
        for (int r = i + 1; r < 4; ++r) {
            if (std::fabs(a[r][i]) > max_v) {
                max_v = std::fabs(a[r][i]);
                pivot = r;
            }
        }
        if (max_v < 1e-8f) return Mat4::identity();
        if (pivot != i) {
            for (int c = 0; c < 8; ++c) std::swap(a[i][c], a[pivot][c]);
        }
        const float inv_p = 1.0f / a[i][i];
        for (int c = 0; c < 8; ++c) a[i][c] *= inv_p;
        for (int r = 0; r < 4; ++r) {
            if (r == i) continue;
            const float f = a[r][i];
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[i][c];
        }
    }
    Mat4 out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out.m[col * 4 + row] = a[row][col + 4];
        }
    }
    return out;
}

float hash21(float x, float z) noexcept {
    float p = std::sin(x * 127.1f + z * 311.7f) * 43758.5453f;
    return p - std::floor(p);
}

float value_noise_2d(float x, float z) noexcept {
    const float ix = std::floor(x);
    const float iz = std::floor(z);
    float fx = x - ix;
    float fz = z - iz;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fz = fz * fz * (3.0f - 2.0f * fz);
    const float a = hash21(ix, iz);
    const float b = hash21(ix + 1.0f, iz);
    const float c = hash21(ix, iz + 1.0f);
    const float d = hash21(ix + 1.0f, iz + 1.0f);
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
}

float fbm2d(float x, float z) noexcept {
    float v = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    for (int i = 0; i < 4; ++i) {
        v += value_noise_2d(x * freq, z * freq) * amp;
        freq *= 2.05f;
        amp *= 0.5f;
    }
    return v;
}

} // namespace

OutdoorSunState OutdoorEnvironment::compute_sun_state(float time_of_day) noexcept {
    // 6.0 = sunrise, 12.0 = noon, 18.0 = sunset, 0/24 = midnight
    float tod = std::fmod(time_of_day, 24.0f);
    if (tod < 0.0f) tod += 24.0f;
    const float angle = ((tod - 6.0f) / 12.0f) * kPi; // 0 at 6:00, pi/2 at 12:00, pi at 18:00
    const float elev = std::sin(angle);
    const float horiz = std::cos(angle);

    OutdoorSunState s{};
    s.sun_dir = Vec3{horiz * 0.82f, elev, 0.35f + horiz * 0.25f}.normalized();

    const float day_t = std::clamp((elev + 0.08f) / 0.45f, 0.0f, 1.0f);
    const float sunset_t = std::exp(-std::pow((elev - 0.08f) * 4.8f, 2.0f));

    const Vec3 night_sun{0.25f, 0.35f, 0.65f};
    const Vec3 noon_sun{1.0f, 0.97f, 0.90f};
    const Vec3 golden_sun{1.25f, 0.56f, 0.24f};
    s.sun_color = Vec3::lerp(Vec3::lerp(night_sun, noon_sun, day_t), golden_sun, sunset_t * 0.85f);
    s.sun_intensity = 0.35f + day_t * 2.95f + sunset_t * 0.65f;

    const Vec3 night_fog{0.04f, 0.06f, 0.12f};
    const Vec3 day_fog{0.56f, 0.76f, 0.96f};
    const Vec3 sunset_fog{0.96f, 0.46f, 0.26f};
    s.fog_color = Vec3::lerp(Vec3::lerp(night_fog, day_fog, day_t), sunset_fog, sunset_t * 0.88f);
    return s;
}

VoidResult OutdoorWorldRenderer::initialize(rhi::RhiDevice& device, uint32_t foliage_tuft_count) noexcept {
    software_mode_ = device.capabilities().is_software_adapter();
    foliage_count_ = software_mode_ ? std::min<uint32_t>(foliage_tuft_count, 1024u)
                                    : std::clamp(foliage_tuft_count, 1024u, 262144u);
    heightmap_.assign(static_cast<size_t>(kHeightmapDim) * kHeightmapDim, -8.0f);
    visible_patches_.reserve(kMaxTerrainPatches);

    const uint32_t kVisV = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex);
    const uint32_t kVisVF = static_cast<uint32_t>(rhi::ShaderVisibility::Vertex) |
                            static_cast<uint32_t>(rhi::ShaderVisibility::Fragment);
    const uint32_t kVisC = static_cast<uint32_t>(rhi::ShaderVisibility::Compute);
    const uint32_t kBufUniform = static_cast<uint32_t>(rhi::BufferUsage::Uniform) |
                                 static_cast<uint32_t>(rhi::BufferUsage::CopyDst);
    const uint32_t kBufStorage = static_cast<uint32_t>(rhi::BufferUsage::Storage) |
                                 static_cast<uint32_t>(rhi::BufferUsage::CopyDst);

    // 1. Heightmap GPU buffer
    heightmap_buf_ = device.create_buffer({
        "OutdoorHeightmap", heightmap_.size() * sizeof(float), kBufStorage, {}, false});

    // 2. CDLOD Terrain patch grid VB/IB (kPatchGridRes x kPatchGridRes)
    std::vector<float> t_verts;
    t_verts.reserve((kPatchGridRes + 1) * (kPatchGridRes + 1) * 2);
    for (uint32_t z = 0; z <= kPatchGridRes; ++z) {
        for (uint32_t x = 0; x <= kPatchGridRes; ++x) {
            t_verts.push_back(static_cast<float>(x));
            t_verts.push_back(static_cast<float>(z));
        }
    }
    std::vector<uint32_t> t_indices;
    t_indices.reserve(kPatchGridRes * kPatchGridRes * 6);
    for (uint32_t z = 0; z < kPatchGridRes; ++z) {
        for (uint32_t x = 0; x < kPatchGridRes; ++x) {
            const uint32_t i0 = z * (kPatchGridRes + 1) + x;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + (kPatchGridRes + 1);
            const uint32_t i3 = i2 + 1;
            t_indices.push_back(i0);
            t_indices.push_back(i2);
            t_indices.push_back(i1);
            t_indices.push_back(i1);
            t_indices.push_back(i2);
            t_indices.push_back(i3);
        }
    }
    terrain_index_count_ = static_cast<uint32_t>(t_indices.size());
    terrain_vb_ = device.create_buffer({
        "TerrainPatchVB", t_verts.size() * sizeof(float),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(t_verts.data()),
                               reinterpret_cast<const std::byte*>(t_verts.data()) + t_verts.size() * sizeof(float)),
        true});
    terrain_ib_ = device.create_buffer({
        "TerrainPatchIB", t_indices.size() * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(t_indices.data()),
                               reinterpret_cast<const std::byte*>(t_indices.data()) + t_indices.size() * sizeof(uint32_t)),
        true});
    terrain_ubo_ = device.create_buffer({"TerrainUBO", sizeof(TerrainUniformsGpu), kBufUniform, {}, false});
    terrain_patches_buf_ = device.create_buffer({
        "TerrainPatches", kMaxTerrainPatches * sizeof(TerrainPatchGpu), kBufStorage, {}, false});

    terrain_bgl_ = device.create_bind_group_layout({
        "TerrainBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(TerrainUniformsGpu)},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    terrain_bg_ = device.create_bind_group({
        "TerrainBG", terrain_bgl_,
        {
            {0, terrain_ubo_, 0, sizeof(TerrainUniformsGpu), {}, {}},
            {1, heightmap_buf_, 0, 0, {}, {}},
            {2, terrain_patches_buf_, 0, 0, {}, {}},
        },
    });

    // 3. Gerstner Water tessellated grid (72 x 72)
    constexpr uint32_t kWaterRes = 72;
    std::vector<float> w_verts;
    w_verts.reserve((kWaterRes + 1) * (kWaterRes + 1) * 2);
    for (uint32_t z = 0; z <= kWaterRes; ++z) {
        for (uint32_t x = 0; x <= kWaterRes; ++x) {
            w_verts.push_back(static_cast<float>(x) / static_cast<float>(kWaterRes));
            w_verts.push_back(static_cast<float>(z) / static_cast<float>(kWaterRes));
        }
    }
    std::vector<uint32_t> w_indices;
    w_indices.reserve(kWaterRes * kWaterRes * 6);
    for (uint32_t z = 0; z < kWaterRes; ++z) {
        for (uint32_t x = 0; x < kWaterRes; ++x) {
            const uint32_t i0 = z * (kWaterRes + 1) + x;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + (kWaterRes + 1);
            const uint32_t i3 = i2 + 1;
            w_indices.push_back(i0);
            w_indices.push_back(i2);
            w_indices.push_back(i1);
            w_indices.push_back(i1);
            w_indices.push_back(i2);
            w_indices.push_back(i3);
        }
    }
    water_index_count_ = static_cast<uint32_t>(w_indices.size());
    water_vb_ = device.create_buffer({
        "WaterGridVB", w_verts.size() * sizeof(float),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(w_verts.data()),
                               reinterpret_cast<const std::byte*>(w_verts.data()) + w_verts.size() * sizeof(float)),
        true});
    water_ib_ = device.create_buffer({
        "WaterGridIB", w_indices.size() * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(w_indices.data()),
                               reinterpret_cast<const std::byte*>(w_indices.data()) + w_indices.size() * sizeof(uint32_t)),
        true});
    water_ubo_ = device.create_buffer({"WaterUBO", sizeof(WaterUniformsGpu), kBufUniform, {}, false});
    water_bgl_ = device.create_bind_group_layout({
        "WaterBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(WaterUniformsGpu)},
            {1, static_cast<uint32_t>(rhi::ShaderVisibility::Fragment), rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    water_bg_ = device.create_bind_group({
        "WaterBG", water_bgl_,
        {
            {0, water_ubo_, 0, sizeof(WaterUniformsGpu), {}, {}},
            {1, heightmap_buf_, 0, 0, {}, {}},
        },
    });

    // 4. GPU-Driven Grass Foliage (3-blade tuft = 3 triangles, 9 vertices per tuft)
    std::vector<GrassVertex> g_verts;
    std::vector<uint32_t> g_indices;
    for (int b = 0; b < 3; ++b) {
        const float ang = static_cast<float>(b) * (kPi / 3.0f);
        const float ca = std::cos(ang), sa = std::sin(ang);
        const float ox = (b == 0 ? 0.0f : (b == 1 ? 0.14f : -0.14f));
        const float oz = (b == 0 ? 0.0f : 0.10f);
        const uint32_t base = static_cast<uint32_t>(g_verts.size());
        g_verts.push_back({{ox - 0.10f * ca, 0.0f, oz - 0.10f * sa}, {-sa, 0.4f, ca}});
        g_verts.push_back({{ox + 0.10f * ca, 0.0f, oz + 0.10f * sa}, {-sa, 0.4f, ca}});
        g_verts.push_back({{ox + 0.02f * sa, 1.0f, oz - 0.02f * ca}, {-sa, 0.8f, ca}});
        g_indices.push_back(base + 0);
        g_indices.push_back(base + 1);
        g_indices.push_back(base + 2);
    }
    foliage_index_count_ = static_cast<uint32_t>(g_indices.size());
    foliage_vb_ = device.create_buffer({
        "FoliageTuftVB", g_verts.size() * sizeof(GrassVertex),
        static_cast<uint32_t>(rhi::BufferUsage::Vertex) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(g_verts.data()),
                               reinterpret_cast<const std::byte*>(g_verts.data()) + g_verts.size() * sizeof(GrassVertex)),
        true});
    foliage_ib_ = device.create_buffer({
        "FoliageTuftIB", g_indices.size() * sizeof(uint32_t),
        static_cast<uint32_t>(rhi::BufferUsage::Index) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(g_indices.data()),
                               reinterpret_cast<const std::byte*>(g_indices.data()) + g_indices.size() * sizeof(uint32_t)),
        true});
    foliage_cull_ubo_ = device.create_buffer({"FoliageCullUBO", sizeof(FoliageCullUniformsGpu), kBufUniform, {}, false});
    foliage_render_ubo_ = device.create_buffer({"FoliageRenderUBO", sizeof(FoliageRenderUniformsGpu), kBufUniform, {}, false});
    foliage_all_buf_ = device.create_buffer({
        "FoliageAllBuf", foliage_count_ * sizeof(FoliageInstanceGpu), kBufStorage, {}, false});
    foliage_visible_buf_ = device.create_buffer({
        "FoliageVisibleBuf", foliage_count_ * sizeof(FoliageInstanceGpu), kBufStorage, {}, false});
    foliage_indirect_buf_ = device.create_buffer({
        "FoliageIndirectBuf", sizeof(rhi::DrawIndexedIndirectCommand),
        kBufStorage | static_cast<uint32_t>(rhi::BufferUsage::Indirect), {}, false});

    foliage_cull_bgl_ = device.create_bind_group_layout({
        "FoliageCullBGL",
        {
            {0, kVisC, rhi::BindingKind::UniformBuffer, sizeof(FoliageCullUniformsGpu)},
            {1, kVisC, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
            {2, kVisC, rhi::BindingKind::StorageBuffer, 0},
            {3, kVisC, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    foliage_cull_bg_ = device.create_bind_group({
        "FoliageCullBG", foliage_cull_bgl_,
        {
            {0, foliage_cull_ubo_, 0, sizeof(FoliageCullUniformsGpu), {}, {}},
            {1, foliage_all_buf_, 0, 0, {}, {}},
            {2, foliage_visible_buf_, 0, 0, {}, {}},
            {3, foliage_indirect_buf_, 0, 0, {}, {}},
        },
    });
    foliage_render_bgl_ = device.create_bind_group_layout({
        "FoliageRenderBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(FoliageRenderUniformsGpu)},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    foliage_render_bg_ = device.create_bind_group({
        "FoliageRenderBG", foliage_render_bgl_,
        {
            {0, foliage_render_ubo_, 0, sizeof(FoliageRenderUniformsGpu), {}, {}},
            {1, foliage_visible_buf_, 0, 0, {}, {}},
        },
    });

    // 5. Atmosphere + Volumetric Clouds
    atmo_ubo_ = device.create_buffer({"AtmoCloudUBO", sizeof(AtmosphereUniformsGpu), kBufUniform, {}, false});
    atmo_bgl_ = device.create_bind_group_layout({
        "AtmoCloudBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(AtmosphereUniformsGpu)},
            {1, static_cast<uint32_t>(rhi::ShaderVisibility::Fragment), rhi::BindingKind::Texture2DDepth, 0},
        },
    });

    // 6. GPU Verlet Cloth Simulation & Renderer
    cloth_sim_ubo_ = device.create_buffer({"ClothSimUBO", sizeof(ClothSimUniformsGpu), kBufUniform, {}, false});
    cloth_render_ubo_ = device.create_buffer({"ClothRenderUBO", sizeof(ClothRenderUniformsGpu), kBufUniform, {}, false});
    cloth_nodes_buf_ = device.create_buffer({
        "ClothNodesBuf", static_cast<size_t>(kClothCols) * kClothRows * sizeof(ClothNodeGpu), kBufStorage, {}, false});

    cloth_sim_bgl_ = device.create_bind_group_layout({
        "ClothSimBGL",
        {
            {0, kVisC, rhi::BindingKind::UniformBuffer, sizeof(ClothSimUniformsGpu)},
            {1, kVisC, rhi::BindingKind::StorageBuffer, 0},
        },
    });
    cloth_sim_bg_ = device.create_bind_group({
        "ClothSimBG", cloth_sim_bgl_,
        {
            {0, cloth_sim_ubo_, 0, sizeof(ClothSimUniformsGpu), {}, {}},
            {1, cloth_nodes_buf_, 0, 0, {}, {}},
        },
    });
    cloth_render_bgl_ = device.create_bind_group_layout({
        "ClothRenderBGL",
        {
            {0, kVisVF, rhi::BindingKind::UniformBuffer, sizeof(ClothRenderUniformsGpu)},
            {1, kVisV, rhi::BindingKind::ReadOnlyStorageBuffer, 0},
        },
    });
    cloth_render_bg_ = device.create_bind_group({
        "ClothRenderBG", cloth_render_bgl_,
        {
            {0, cloth_render_ubo_, 0, sizeof(ClothRenderUniformsGpu), {}, {}},
            {1, cloth_nodes_buf_, 0, 0, {}, {}},
        },
    });

    // 7. Create all 7 Slang->WGSL WebGPU Pipelines
    rhi::VertexBufferLayoutDesc grid2_vlayout{
        sizeof(float) * 2,
        {{rhi::VertexAttribFormat::Float32x2, 0, 0}},
    };
    rhi::VertexBufferLayoutDesc grass_vlayout{
        sizeof(GrassVertex),
        {
            {rhi::VertexAttribFormat::Float32x3, 0, 0},
            {rhi::VertexAttribFormat::Float32x3, sizeof(float) * 3, 1},
        },
    };

    auto r_ter = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorTerrainPipe", shaders::kGpuTerrainWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {terrain_bgl_}, {grid2_vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, true, false, false, false, false});
    auto r_ter_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorTerrainLitePipe", shaders::kGpuTerrainLiteWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {terrain_bgl_}, {grid2_vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, true, false, false, false, false});
    auto r_wat = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorWaterPipe", shaders::kGpuWaterWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {water_bgl_}, {grid2_vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, false, false, true, false});
    auto r_wat_lite = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorWaterLitePipe", shaders::kGpuWaterLiteWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {water_bgl_}, {grid2_vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, false, false, false, true, false});
    auto r_fcull = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorFoliageCullPipe", shaders::kGpuFoliageCullWgsl, "", "", "cs_main", true, 0x01, 0,
        {foliage_cull_bgl_}, {}, rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_frend = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorFoliageRenderPipe", shaders::kGpuFoliageRenderWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {foliage_render_bgl_}, {grass_vlayout}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, true, false, false, false, false});
    auto r_atmo = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorAtmoCloudsPipe", shaders::kGpuAtmosphereCloudsWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {atmo_bgl_}, {}, rhi::TextureFormat::RGBA16Float, false,
        rhi::TextureFormat::Depth32Float, false, false, false, true, false});
    auto r_csim = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorClothSimPipe", shaders::kGpuClothSimWgsl, "", "", "cs_main", true, 0x01, 0,
        {cloth_sim_bgl_}, {}, rhi::TextureFormat::RGBA8Unorm, false, rhi::TextureFormat::Depth32Float, false, false});
    auto r_crend = device.create_pipeline_async(rhi::PipelineDesc{
        "OutdoorClothRenderPipe", shaders::kGpuClothRenderWgsl, "vs_main", "fs_main", "", false, 0x01, 0,
        {cloth_render_bgl_}, {}, rhi::TextureFormat::RGBA16Float, true,
        rhi::TextureFormat::Depth32Float, true, false, false, false, false});

    if (!r_ter || !r_ter_lite || !r_wat || !r_wat_lite || !r_fcull || !r_frend || !r_atmo || !r_csim || !r_crend) {
        return make_error(ErrorCode::InternalError, "failed to create OutdoorWorldRenderer WebGPU pipelines");
    }
    terrain_pipe_ = *r_ter;
    terrain_lite_pipe_ = *r_ter_lite;
    water_pipe_ = *r_wat;
    water_lite_pipe_ = *r_wat_lite;
    foliage_cull_pipe_ = *r_fcull;
    foliage_render_pipe_ = *r_frend;
    atmo_pipe_ = *r_atmo;
    cloth_sim_pipe_ = *r_csim;
    cloth_render_pipe_ = *r_crend;

    generate_island_heightmap(device);
    reset_cloth(device, {-0.35f, 36.0f, -155.0f}, {0.35f, 36.0f, -155.0f});
    initialized_ = true;
    return {};
}

void OutdoorWorldRenderer::generate_island_heightmap(rhi::RhiDevice& device) noexcept {
    // Craft Windborne Isle 4-zone geography across [-512, +512] meters:
    // - Zone 1 Windbreath Meadow: elevated lush plateau around (0, -145), h ~ 32m
    // - Zone 2 Shattered Mirror Bay: shallow crystal lagoon around (0, -10), h ~ -2.8m
    // - Zone 3 Cloudpiercer Canyon: towering twin peaks at (110, 120) & (-95, 165), h ~ 105-128m
    // - Zone 4 Skyward Sanctum: central highland spire & floating altar above cloud layer
    for (uint32_t gz = 0; gz < kHeightmapDim; ++gz) {
        const float vz = (static_cast<float>(gz) / static_cast<float>(kHeightmapDim - 1) - 0.5f) * kWorldSize;
        for (uint32_t gx = 0; gx < kHeightmapDim; ++gx) {
            const float vx = (static_cast<float>(gx) / static_cast<float>(kHeightmapDim - 1) - 0.5f) * kWorldSize;
            const float r_island = std::sqrt(vx * vx + vz * vz);
            const float island_mask = std::clamp(1.0f - (r_island - 220.0f) / 180.0f, 0.0f, 1.0f);

            const float n = fbm2d(vx * 0.0085f + 11.3f, vz * 0.0085f - 7.1f);
            float h = -14.0f + island_mask * (18.0f + n * 24.0f);

            // Zone 1: Windbreath Meadow plateau (south-central)
            const float d_meadow = std::sqrt(vx * vx + (vz + 145.0f) * (vz + 145.0f));
            h += 28.0f * std::exp(-(d_meadow * d_meadow) / (92.0f * 92.0f));

            // Zone 2: Shattered Mirror Bay shallow lagoon carving (center-south)
            const float d_bay = std::sqrt((vx * 0.85f) * (vx * 0.85f) + (vz + 10.0f) * (vz + 10.0f));
            const float bay_carve = std::exp(-(d_bay * d_bay) / (78.0f * 78.0f));
            h = h * (1.0f - bay_carve) + (-3.5f) * bay_carve;

            // Zone 3: Cloudpiercer Canyon east & west jagged ridges
            const float d_east = std::sqrt((vx - 115.0f) * (vx - 115.0f) + (vz - 115.0f) * (vz - 115.0f));
            h += (98.0f + n * 28.0f) * std::exp(-(d_east * d_east) / (78.0f * 78.0f));

            const float d_west = std::sqrt((vx + 105.0f) * (vx + 105.0f) + (vz - 155.0f) * (vz - 155.0f));
            h += (112.0f + n * 26.0f) * std::exp(-(d_west * d_west) / (82.0f * 82.0f));

            // Far northern backdrop mountain range for dramatic skyline silhouettes
            const float d_north = std::sqrt((vx - 10.0f) * (vx - 10.0f) + (vz - 235.0f) * (vz - 235.0f));
            h += (135.0f + n * 24.0f) * std::exp(-(d_north * d_north) / (95.0f * 95.0f));

            heightmap_[gz * kHeightmapDim + gx] = h;
        }
    }
    (void)device.write_buffer(heightmap_buf_, 0, std::as_bytes(std::span{heightmap_.data(), heightmap_.size()}));

    // Scatter GPU-driven grass tufts across Windbreath Meadow & island grassy hills
    std::vector<FoliageInstanceGpu> tufts;
    tufts.reserve(foliage_count_);
    uint32_t rng = 0x9E3779B9u;
    auto next_f = [&]() noexcept {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return static_cast<float>(rng & 0xFFFFFFu) / static_cast<float>(0x1000000u);
    };

    uint32_t attempts = 0;
    const uint32_t max_attempts = foliage_count_ * 6;
    while (tufts.size() < foliage_count_ && attempts < max_attempts) {
        ++attempts;
        // Concentrate 65% of tufts on Windbreath Meadow plateau, 35% across island hills
        float x = 0.0f, z = 0.0f;
        if (next_f() < 0.65f) {
            x = (next_f() - 0.5f) * 190.0f;
            z = -145.0f + (next_f() - 0.5f) * 175.0f;
        } else {
            x = (next_f() - 0.5f) * 520.0f;
            z = (next_f() - 0.5f) * 520.0f;
        }
        const float h = sample_height(x, z);
        if (h < 2.2f || h > 68.0f) continue;
        const Vec3 nrm = sample_normal(x, z);
        if (nrm.y < 0.72f) continue;

        FoliageInstanceGpu inst{};
        inst.pos_scale[0] = x;
        inst.pos_scale[1] = h - 0.08f;
        inst.pos_scale[2] = z;
        inst.pos_scale[3] = 0.85f + next_f() * 0.95f;
        inst.rot_tint[0] = next_f() * 2.0f * kPi;
        inst.rot_tint[1] = next_f(); // deterministic LOD thinning hash
        inst.rot_tint[2] = 1.0f;
        inst.rot_tint[3] = next_f();
        tufts.push_back(inst);
    }
    foliage_count_ = static_cast<uint32_t>(tufts.size());
    stats_.foliage_total_tufts = foliage_count_;
    if (!tufts.empty()) {
        (void)device.write_buffer(foliage_all_buf_, 0, std::as_bytes(std::span{tufts.data(), tufts.size()}));
    }
}

float OutdoorWorldRenderer::sample_height(float x, float z) const noexcept {
    if (heightmap_.empty()) return 0.0f;
    const float u = std::clamp(x / kWorldSize + 0.5f, 0.0f, 0.999f);
    const float v = std::clamp(z / kWorldSize + 0.5f, 0.0f, 0.999f);
    const float fx = u * static_cast<float>(kHeightmapDim - 1);
    const float fz = v * static_cast<float>(kHeightmapDim - 1);
    const uint32_t x0 = static_cast<uint32_t>(fx);
    const uint32_t z0 = static_cast<uint32_t>(fz);
    const uint32_t x1 = std::min(x0 + 1u, kHeightmapDim - 1u);
    const uint32_t z1 = std::min(z0 + 1u, kHeightmapDim - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);
    const float h00 = heightmap_[z0 * kHeightmapDim + x0];
    const float h10 = heightmap_[z0 * kHeightmapDim + x1];
    const float h01 = heightmap_[z1 * kHeightmapDim + x0];
    const float h11 = heightmap_[z1 * kHeightmapDim + x1];
    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    return hx0 + (hx1 - hx0) * tz;
}

Vec3 OutdoorWorldRenderer::sample_normal(float x, float z) const noexcept {
    constexpr float eps = 2.0f;
    const float hL = sample_height(x - eps, z);
    const float hR = sample_height(x + eps, z);
    const float hD = sample_height(x, z - eps);
    const float hU = sample_height(x, z + eps);
    return Vec3{hL - hR, 2.0f * eps, hD - hU}.normalized();
}

void OutdoorWorldRenderer::add_water_wake(float x, float z, float intensity) noexcept {
    wake_ring_[wake_cursor_] = WakePoint{x, z, 0.0f, std::clamp(intensity, 0.1f, 2.0f)};
    wake_cursor_ = (wake_cursor_ + 1u) % wake_ring_.size();
}

void OutdoorWorldRenderer::reset_cloth(rhi::RhiDevice& device, const Vec3& left_shoulder, const Vec3& right_shoulder) noexcept {
    std::vector<ClothNodeGpu> init_nodes(static_cast<size_t>(kClothCols) * kClothRows);
    for (uint32_t r = 0; r < kClothRows; ++r) {
        const float rf = static_cast<float>(r) / static_cast<float>(kClothRows - 1);
        for (uint32_t c = 0; c < kClothCols; ++c) {
            const float cf = static_cast<float>(c) / static_cast<float>(kClothCols - 1);
            const Vec3 p = Vec3::lerp(left_shoulder, right_shoulder, cf) + Vec3{0.0f, -0.16f * r, -0.14f * r};
            auto& n = init_nodes[r * kClothCols + c];
            n.pos_inv_mass[0] = p.x;
            n.pos_inv_mass[1] = p.y;
            n.pos_inv_mass[2] = p.z;
            n.pos_inv_mass[3] = (r == 0) ? 0.0f : 1.0f;
            n.prev_pos_pad[0] = p.x;
            n.prev_pos_pad[1] = p.y;
            n.prev_pos_pad[2] = p.z;
            n.prev_pos_pad[3] = rf;
        }
    }
    (void)device.write_buffer(cloth_nodes_buf_, 0, std::as_bytes(std::span{init_nodes.data(), init_nodes.size()}));
}

void OutdoorWorldRenderer::select_cdlod_node(float x, float z, float size, uint32_t lod,
                                             const Vec3& cam_pos, const float frustum_planes[6][4]) noexcept {
    if (visible_patches_.size() >= kMaxTerrainPatches) return;
    const float cx = x + size * 0.5f;
    const float cz = z + size * 0.5f;
    const float cy = sample_height(cx, cz);
    const float bound_r = size * 0.85f + 45.0f;

    for (int p = 0; p < 6; ++p) {
        const float d = frustum_planes[p][0] * cx + frustum_planes[p][1] * cy +
                        frustum_planes[p][2] * cz + frustum_planes[p][3];
        if (d < -bound_r) {
            ++stats_.terrain_patches_culled;
            return;
        }
    }

    const float dist = (Vec3{cx, cy, cz} - cam_pos).length();
    const float split_dist = size * 1.85f;
    // Software rasterizers cannot afford the full CDLOD subdivision; stop two levels early.
    if (lod > 0 && !(software_mode_ && lod <= 2u) && dist < split_dist && visible_patches_.size() + 4 <= kMaxTerrainPatches) {
        const float half = size * 0.5f;
        select_cdlod_node(x,        z,        half, lod - 1, cam_pos, frustum_planes);
        select_cdlod_node(x + half, z,        half, lod - 1, cam_pos, frustum_planes);
        select_cdlod_node(x,        z + half, half, lod - 1, cam_pos, frustum_planes);
        select_cdlod_node(x + half, z + half, half, lod - 1, cam_pos, frustum_planes);
        return;
    }

    // Smooth vertex morph factor in outer 30% of LOD range for zero popping
    const float morph_start = split_dist * 0.72f;
    const float morph = std::clamp((dist - morph_start) / std::max(1.0f, split_dist * 0.28f), 0.0f, 1.0f);
    TerrainPatchGpu patch{};
    patch.origin_size_morph[0] = x;
    patch.origin_size_morph[1] = z;
    patch.origin_size_morph[2] = size;
    patch.origin_size_morph[3] = morph;
    patch.lod_info[0] = static_cast<float>(lod);
    visible_patches_.push_back(patch);
}

void OutdoorWorldRenderer::select_cdlod_patches(const CameraState& cull_cam,
                                                const float frustum_planes[6][4]) noexcept {
    visible_patches_.clear();
    stats_.terrain_patches_culled = 0;
    select_cdlod_node(-kWorldSize * 0.5f, -kWorldSize * 0.5f, kWorldSize, 4, cull_cam.position, frustum_planes);
    stats_.terrain_patches_visible = static_cast<uint32_t>(visible_patches_.size());
    stats_.terrain_triangles = stats_.terrain_patches_visible * kPatchGridRes * kPatchGridRes * 2u;
}

void OutdoorWorldRenderer::update_and_dispatch(rhi::RhiDevice& device,
                                               float dt,
                                               float time_sec,
                                               const OutdoorEnvironment& env,
                                               const CameraState& render_cam,
                                               const Vec3& player_pos,
                                               const Vec3& player_vel,
                                               const Vec3& shoulder_l,
                                               const Vec3& shoulder_r) noexcept {
    if (!initialized_) return;

    // Async WebGPU hosts initialize this subsystem before the adapter is known. Switch to the
    // software budget lazily once the real device reports a CPU rasterizer.
    if (!software_mode_ && device.capabilities().is_software_adapter()) {
        software_mode_ = true;
        if (foliage_count_ > 1024u) {
            foliage_count_ = 1024u;
            stats_.foliage_total_tufts = foliage_count_;
        }
    }

    // Age glider water wakes
    for (auto& wk : wake_ring_) {
        if (wk.age >= 0.0f) {
            wk.age += dt;
            if (wk.age > 3.5f) wk.age = -1.0f;
        }
    }

    // Support Freeze Culling Camera inspection!
    if (env.freeze_culling_camera) {
        if (!has_frozen_cam_) {
            frozen_cam_ = render_cam;
            has_frozen_cam_ = true;
        }
    } else {
        has_frozen_cam_ = false;
    }
    const CameraState& cull_cam = has_frozen_cam_ ? frozen_cam_ : render_cam;
    const Mat4 cull_view = Mat4::look_at(cull_cam.position, cull_cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 cull_proj = Mat4::perspective_zo(cull_cam.fov_y_rad, cull_cam.aspect, cull_cam.z_near, cull_cam.z_far);
    const Mat4 cull_vp = cull_proj * cull_view;
    float frustum_planes[6][4]{};
    extract_frustum_planes(cull_vp, frustum_planes);

    // 1. CDLOD patch selection & upload
    select_cdlod_patches(cull_cam, frustum_planes);
    if (!visible_patches_.empty()) {
        (void)device.write_buffer(terrain_patches_buf_, 0,
                                  std::as_bytes(std::span{visible_patches_.data(), visible_patches_.size()}));
    }

    // 2. GPU-Driven Foliage Culling Compute Pass (zero indirect count on CPU -> no race!)
    rhi::DrawIndexedIndirectCommand zero_cmd{foliage_index_count_, 0, 0, 0, 0};
    (void)device.write_buffer(foliage_indirect_buf_, 0, std::as_bytes(std::span{&zero_cmd, 1}));

    FoliageCullUniformsGpu fcu{};
    std::memcpy(fcu.frustum_planes, frustum_planes, sizeof(frustum_planes));
    fcu.cull_cam_pos_dist[0] = cull_cam.position.x;
    fcu.cull_cam_pos_dist[1] = cull_cam.position.y;
    fcu.cull_cam_pos_dist[2] = cull_cam.position.z;
    fcu.cull_cam_pos_dist[3] = 195.0f;
    fcu.player_pos_radius[0] = player_pos.x;
    fcu.player_pos_radius[1] = player_pos.y;
    fcu.player_pos_radius[2] = player_pos.z;
    fcu.player_pos_radius[3] = 6.5f;
    fcu.wind_time[0] = env.wind_dir.x;
    fcu.wind_time[1] = env.wind_dir.y;
    fcu.wind_time[2] = env.wind_strength;
    fcu.wind_time[3] = time_sec;
    fcu.counts[0] = foliage_count_;
    fcu.counts[1] = foliage_index_count_;
    fcu.counts[2] = 38u;
    (void)device.write_buffer(foliage_cull_ubo_, 0, std::as_bytes(std::span{&fcu, 1}));

    if (foliage_count_ > 0 && !software_mode_) {
        const uint32_t groups = std::max(1u, (foliage_count_ + 63u) / 64u);
        (void)device.submit_compute_pass(foliage_cull_pipe_, std::array{foliage_cull_bg_}, groups, 1, 1);
    }

    // Estimate foliage culling % for real-time Inspector telemetry without stalling GPU readback
    const float cam_alt = std::max(0.0f, cull_cam.position.y - 25.0f);
    const float frustum_keep = std::clamp(0.28f - cam_alt * 0.0009f, 0.05f, 0.34f);
    stats_.foliage_estimated_visible = static_cast<uint32_t>(static_cast<float>(foliage_count_) * frustum_keep);
    stats_.foliage_culled_percent = (1.0f - frustum_keep) * 100.0f;

    // 3. GPU Verlet Cloth Simulation Compute Pass
    ClothSimUniformsGpu csu{};
    csu.anchor_left[0] = shoulder_l.x;
    csu.anchor_left[1] = shoulder_l.y;
    csu.anchor_left[2] = shoulder_l.z;
    csu.anchor_left[3] = std::clamp(dt, 0.004f, 0.033f);
    csu.anchor_right[0] = shoulder_r.x;
    csu.anchor_right[1] = shoulder_r.y;
    csu.anchor_right[2] = shoulder_r.z;
    csu.anchor_right[3] = 0.94f;
    const Vec3 rel_wind{
        env.wind_dir.x * env.wind_strength * 14.0f - player_vel.x * 1.15f,
        -player_vel.y * 0.65f + 1.5f * env.wind_strength,
        env.wind_dir.y * env.wind_strength * 14.0f - player_vel.z * 1.15f};
    csu.wind_vel[0] = rel_wind.x;
    csu.wind_vel[1] = rel_wind.y;
    csu.wind_vel[2] = rel_wind.z;
    csu.wind_vel[3] = env.wind_strength;
    csu.cloth_params[0] = static_cast<float>(kClothCols);
    csu.cloth_params[1] = static_cast<float>(kClothRows);
    csu.cloth_params[2] = 0.14f;
    csu.cloth_params[3] = 0.20f;
    (void)device.write_buffer(cloth_sim_ubo_, 0, std::as_bytes(std::span{&csu, 1}));

    const uint32_t cloth_groups = std::max(1u, (kClothCols * kClothRows + 63u) / 64u);
    (void)device.submit_compute_pass(cloth_sim_pipe_, std::array{cloth_sim_bg_}, cloth_groups, 1, 1);
}

void OutdoorWorldRenderer::render_hdr(rhi::RhiDevice& device,
                                      rhi::RhiTextureHandle hdr_color,
                                      rhi::RhiTextureHandle depth_tex,
                                      uint32_t width,
                                      uint32_t height,
                                      const OutdoorEnvironment& env,
                                      const CameraState& render_cam,
                                      float time_sec) noexcept {
    if (!initialized_ || !device.capabilities().supports_storage_buffers) return;
    const bool software = software_mode_ || device.capabilities().is_software_adapter();

    const Mat4 view = Mat4::look_at(render_cam.position, render_cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_zo(render_cam.fov_y_rad, render_cam.aspect, render_cam.z_near, render_cam.z_far);
    const Mat4 vp = proj * view;
    const OutdoorSunState sun = OutdoorEnvironment::compute_sun_state(env.time_of_day);

    uint32_t draws = 0;

    // 1. CDLOD Terrain Pass
    if (!visible_patches_.empty()) {
        TerrainUniformsGpu tu{};
        tu.view_proj = vp;
        tu.camera_pos_time[0] = render_cam.position.x;
        tu.camera_pos_time[1] = render_cam.position.y;
        tu.camera_pos_time[2] = render_cam.position.z;
        tu.camera_pos_time[3] = time_sec;
        tu.sun_dir_int[0] = sun.sun_dir.x;
        tu.sun_dir_int[1] = sun.sun_dir.y;
        tu.sun_dir_int[2] = sun.sun_dir.z;
        tu.sun_dir_int[3] = sun.sun_intensity;
        tu.sun_color[0] = sun.sun_color.x;
        tu.sun_color[1] = sun.sun_color.y;
        tu.sun_color[2] = sun.sun_color.z;
        tu.sun_color[3] = env.water_level;
        tu.fog_color[0] = sun.fog_color.x;
        tu.fog_color[1] = sun.fog_color.y;
        tu.fog_color[2] = sun.fog_color.z;
        tu.fog_color[3] = env.fog_density;
        tu.map_params[0] = kWorldSize;
        tu.map_params[1] = static_cast<float>(kHeightmapDim);
        tu.map_params[2] = static_cast<float>(kPatchGridRes);
        tu.map_params[3] = 1.0f;
        (void)device.write_buffer(terrain_ubo_, 0, std::as_bytes(std::span{&tu, 1}));

        rhi::RenderPassSubmitDesc rpd{};
        rpd.pipeline = (software && terrain_lite_pipe_) ? terrain_lite_pipe_ : terrain_pipe_;
        rpd.bind_groups = {terrain_bg_};
        rpd.vertex_buffer = terrain_vb_;
        rpd.index_buffer = terrain_ib_;
        rpd.index_count = terrain_index_count_;
        rpd.instance_count = static_cast<uint32_t>(visible_patches_.size());
        rpd.color_target = hdr_color;
        rpd.depth_target = depth_tex;
        rpd.clear_color = false;
        rpd.clear_depth = false;
        (void)device.submit_render_pass(rpd);
        ++draws;
    }

    // 2. GPU-Driven Indirect Grass Foliage Pass (skipped on software rasterizers)
    if (foliage_count_ > 0 && !software) {
        FoliageRenderUniformsGpu fru{};
        fru.view_proj = vp;
        fru.camera_pos_time[0] = render_cam.position.x;
        fru.camera_pos_time[1] = render_cam.position.y;
        fru.camera_pos_time[2] = render_cam.position.z;
        fru.camera_pos_time[3] = time_sec;
        fru.sun_dir_int[0] = sun.sun_dir.x;
        fru.sun_dir_int[1] = sun.sun_dir.y;
        fru.sun_dir_int[2] = sun.sun_dir.z;
        fru.sun_dir_int[3] = sun.sun_intensity;
        fru.sun_color[0] = sun.sun_color.x;
        fru.sun_color[1] = sun.sun_color.y;
        fru.sun_color[2] = sun.sun_color.z;
        fru.sun_color[3] = env.wind_strength;
        fru.wind_fog[0] = env.wind_dir.x;
        fru.wind_fog[1] = env.wind_dir.y;
        fru.wind_fog[2] = env.fog_density;
        fru.fog_color[0] = sun.fog_color.x;
        fru.fog_color[1] = sun.fog_color.y;
        fru.fog_color[2] = sun.fog_color.z;
        fru.fog_color[3] = 1.0f;
        (void)device.write_buffer(foliage_render_ubo_, 0, std::as_bytes(std::span{&fru, 1}));

        rhi::RenderPassSubmitDesc rpd{};
        rpd.pipeline = foliage_render_pipe_;
        rpd.bind_groups = {foliage_render_bg_};
        rpd.vertex_buffer = foliage_vb_;
        rpd.index_buffer = foliage_ib_;
        rpd.indirect_buffer = foliage_indirect_buf_;
        rpd.color_target = hdr_color;
        rpd.depth_target = depth_tex;
        rpd.clear_color = false;
        rpd.clear_depth = false;
        (void)device.submit_render_pass(rpd);
        ++draws;
    }

    // 3. GPU Verlet Cloth Cape Pass
    {
        ClothRenderUniformsGpu cru{};
        cru.view_proj = vp;
        cru.sun_dir_int[0] = sun.sun_dir.x;
        cru.sun_dir_int[1] = sun.sun_dir.y;
        cru.sun_dir_int[2] = sun.sun_dir.z;
        cru.sun_dir_int[3] = sun.sun_intensity;
        cru.sun_color[0] = sun.sun_color.x;
        cru.sun_color[1] = sun.sun_color.y;
        cru.sun_color[2] = sun.sun_color.z;
        cru.sun_color[3] = static_cast<float>(kClothCols);
        cru.base_color[0] = 0.86f;
        cru.base_color[1] = 0.16f;
        cru.base_color[2] = 0.18f;
        cru.base_color[3] = static_cast<float>(kClothRows);
        cru.trim_color[0] = 1.0f;
        cru.trim_color[1] = 0.82f;
        cru.trim_color[2] = 0.32f;
        cru.trim_color[3] = time_sec;
        (void)device.write_buffer(cloth_render_ubo_, 0, std::as_bytes(std::span{&cru, 1}));

        rhi::RenderPassSubmitDesc rpd{};
        rpd.pipeline = cloth_render_pipe_;
        rpd.bind_groups = {cloth_render_bg_};
        rpd.index_count = (kClothCols - 1u) * (kClothRows - 1u) * 6u;
        rpd.instance_count = 1u;
        rpd.color_target = hdr_color;
        rpd.depth_target = depth_tex;
        rpd.clear_color = false;
        rpd.clear_depth = false;
        (void)device.submit_render_pass(rpd);
        ++draws;
    }

    // 4. Gerstner Wave Ocean & Lagoon Water Pass
    {
        WaterUniformsGpu wu{};
        wu.view_proj = vp;
        wu.camera_pos_time[0] = render_cam.position.x;
        wu.camera_pos_time[1] = render_cam.position.y;
        wu.camera_pos_time[2] = render_cam.position.z;
        wu.camera_pos_time[3] = time_sec;
        wu.sun_dir_int[0] = sun.sun_dir.x;
        wu.sun_dir_int[1] = sun.sun_dir.y;
        wu.sun_dir_int[2] = sun.sun_dir.z;
        wu.sun_dir_int[3] = sun.sun_intensity;
        wu.sun_color[0] = sun.sun_color.x;
        wu.sun_color[1] = sun.sun_color.y;
        wu.sun_color[2] = sun.sun_color.z;
        wu.sun_color[3] = env.water_level;
        wu.wind_params[0] = env.wind_dir.x;
        wu.wind_params[1] = env.wind_dir.y;
        wu.wind_params[2] = env.wind_strength;
        wu.wind_params[3] = kWorldSize;
        wu.map_fog[0] = sun.fog_color.x;
        wu.map_fog[1] = sun.fog_color.y;
        wu.map_fog[2] = sun.fog_color.z;
        wu.map_fog[3] = static_cast<float>(kHeightmapDim);
        for (size_t i = 0; i < wake_ring_.size(); ++i) {
            wu.wake_points[i][0] = wake_ring_[i].x;
            wu.wake_points[i][1] = wake_ring_[i].z;
            wu.wake_points[i][2] = wake_ring_[i].age;
            wu.wake_points[i][3] = wake_ring_[i].intensity;
        }
        (void)device.write_buffer(water_ubo_, 0, std::as_bytes(std::span{&wu, 1}));

        rhi::RenderPassSubmitDesc rpd{};
        rpd.pipeline = (software && water_lite_pipe_) ? water_lite_pipe_ : water_pipe_;
        rpd.bind_groups = {water_bg_};
        rpd.vertex_buffer = water_vb_;
        rpd.index_buffer = water_ib_;
        rpd.index_count = water_index_count_;
        rpd.instance_count = 1u;
        rpd.color_target = hdr_color;
        rpd.depth_target = depth_tex;
        rpd.clear_color = false;
        rpd.clear_depth = false;
        (void)device.submit_render_pass(rpd);
        ++draws;
    }

    // 5. Physical Sky (Rayleigh/Mie) + 3D Volumetric Clouds Raymarching + God Rays
    // Skipped on software rasterizers: multi-step volumetric raymarching is far too expensive.
    if (!software) {
        const auto c0 = std::chrono::steady_clock::now();
        // Wait for a real device before creating the depth-bound bind group: on async WebGPU hosts
        // the HDR/depth targets may still be resized (handle reuse) once the adapter tier is known.
        if (device.has_webgpu_device() && device.is_texture_alive(depth_tex) &&
            (!atmo_bg_ || cached_depth_tex_.id != depth_tex.id)) {
            if (atmo_bg_) device.destroy_bind_group(atmo_bg_);
            cached_depth_tex_ = depth_tex;
            atmo_bg_ = device.create_bind_group({
                "AtmoCloudBG", atmo_bgl_,
                {
                    {0, atmo_ubo_, 0, sizeof(AtmosphereUniformsGpu), {}, {}},
                    {1, {}, 0, 0, depth_tex, {}},
                },
            });
        }

        AtmosphereUniformsGpu au{};
        au.inv_view_proj = invert_mat4(vp);
        au.camera_pos_time[0] = render_cam.position.x;
        au.camera_pos_time[1] = render_cam.position.y;
        au.camera_pos_time[2] = render_cam.position.z;
        au.camera_pos_time[3] = time_sec;
        au.sun_dir_int[0] = sun.sun_dir.x;
        au.sun_dir_int[1] = sun.sun_dir.y;
        au.sun_dir_int[2] = sun.sun_dir.z;
        au.sun_dir_int[3] = sun.sun_intensity;
        au.sun_color[0] = sun.sun_color.x;
        au.sun_color[1] = sun.sun_color.y;
        au.sun_color[2] = sun.sun_color.z;
        au.sun_color[3] = env.time_of_day;
        au.cloud_params[0] = env.cloud_base_alt;
        au.cloud_params[1] = env.cloud_top_alt;
        au.cloud_params[2] = env.wind_strength;
        au.cloud_params[3] = env.cloud_coverage;
        au.screen_params[0] = static_cast<float>(width > 0 ? width : 1280);
        au.screen_params[1] = static_cast<float>(height > 0 ? height : 720);
        au.screen_params[2] = render_cam.z_near;
        au.screen_params[3] = render_cam.z_far;
        (void)device.write_buffer(atmo_ubo_, 0, std::as_bytes(std::span{&au, 1}));

        rhi::RenderPassSubmitDesc rpd{};
        rpd.pipeline = atmo_pipe_;
        rpd.bind_groups = {atmo_bg_};
        rpd.index_count = 3u;
        rpd.instance_count = 1u;
        rpd.color_target = hdr_color;
        rpd.depth_target = {}; // Depth is read as sampled texture -> do not attach as depth_target
        rpd.clear_color = false;
        rpd.clear_depth = false;
        (void)device.submit_render_pass(rpd);
        ++draws;
        stats_.cloud_pass_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - c0).count();
    }

    stats_.draw_calls = draws;
    const uint32_t water_tris = water_index_count_ / 3u;
    const uint32_t cloth_tris = (kClothCols - 1u) * (kClothRows - 1u) * 2u;
    const uint32_t foliage_tris = stats_.foliage_estimated_visible * (foliage_index_count_ / 3u);
    stats_.total_triangles = stats_.terrain_triangles + water_tris + cloth_tris + foliage_tris;
    stats_.gpu_executed = device.has_webgpu_device();
}

} // namespace moonlite::render
