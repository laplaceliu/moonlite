#include "lunar_sky.hpp"

#include <cmath>
#include <cstddef>

namespace moonlite::lunar_loom {

namespace {

struct alignas(16) SkyUniformsGpu {
    float right_tan[4]{1.0f, 0.0f, 0.0f, 0.85f}; // xyz = camera right, w = tan(halfFov) * aspect
    float up_tan[4]{0.0f, 1.0f, 0.0f, 0.48f};    // xyz = camera up, w = tan(halfFov)
    float fwd_time[4]{0.0f, 0.0f, -1.0f, 0.0f};  // xyz = camera forward, w = time
    float cam_pos_flash[4]{0.0f, 0.0f, 0.0f, 0.0f}; // xyz = camera position, w = gameplay flash
    float params[4]{1280.0f, 720.0f, 0.0f, 0.0f};   // x = width, y = height, z = combo pulse
};
static_assert(sizeof(SkyUniformsGpu) == 80);

const char* kLunarSkyWgsl = R"WGSL(
struct SkyUniforms {
    right_tan : vec4<f32>,
    up_tan : vec4<f32>,
    fwd_time : vec4<f32>,
    cam_pos_flash : vec4<f32>,
    params : vec4<f32>,
};

@group(0) @binding(0) var<uniform> uSky : SkyUniforms;

struct VsOut {
    @builtin(position) clip_pos : vec4<f32>,
    @location(0) ndc : vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vid : u32) -> VsOut {
    var positions = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0),
        vec2<f32>(3.0, -1.0),
        vec2<f32>(-1.0, 3.0)
    );
    let p = positions[vid];
    var out : VsOut;
    out.clip_pos = vec4<f32>(p, 1.0, 1.0);
    out.ndc = p;
    return out;
}

fn hash21(p : vec2<f32>) -> f32 {
    return fract(sin(dot(p, vec2<f32>(127.1, 311.7))) * 43758.5453123);
}

fn hash33(p : vec3<f32>) -> vec3<f32> {
    let q = vec3<f32>(
        dot(p, vec3<f32>(127.1, 311.7, 74.7)),
        dot(p, vec3<f32>(269.5, 183.3, 246.1)),
        dot(p, vec3<f32>(113.5, 271.9, 124.6))
    );
    return fract(sin(q) * 43758.5453123);
}

fn noise3(p : vec3<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (vec3<f32>(3.0) - 2.0 * f);
    let c000 = fract(sin(dot(i + vec3<f32>(0.0, 0.0, 0.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c100 = fract(sin(dot(i + vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c010 = fract(sin(dot(i + vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c110 = fract(sin(dot(i + vec3<f32>(1.0, 1.0, 0.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c001 = fract(sin(dot(i + vec3<f32>(0.0, 0.0, 1.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c101 = fract(sin(dot(i + vec3<f32>(1.0, 0.0, 1.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c011 = fract(sin(dot(i + vec3<f32>(0.0, 1.0, 1.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let c111 = fract(sin(dot(i + vec3<f32>(1.0, 1.0, 1.0), vec3<f32>(127.1, 311.7, 74.7))) * 43758.5453);
    let x00 = mix(c000, c100, u.x);
    let x10 = mix(c010, c110, u.x);
    let x01 = mix(c001, c101, u.x);
    let x11 = mix(c011, c111, u.x);
    return mix(mix(x00, x10, u.y), mix(x01, x11, u.y), u.z);
}

fn fbm3(p : vec3<f32>) -> f32 {
    var value = 0.0;
    var amp = 0.5;
    var q = p;
    for (var i = 0; i < 4; i = i + 1) {
        value = value + noise3(q) * amp;
        q = q * 2.07 + vec3<f32>(13.1, 7.7, 5.3);
        amp = amp * 0.5;
    }
    return value;
}

fn star_layer(ray : vec3<f32>, scale : f32, threshold : f32, time : f32) -> vec3<f32> {
    let p = ray * scale;
    let cell = floor(p);
    let f = fract(p) - vec3<f32>(0.5);
    let rnd = hash33(cell + vec3<f32>(17.0, 3.0, 9.0));
    if (rnd.x < threshold) {
        return vec3<f32>(0.0);
    }
    let offset = (rnd - vec3<f32>(0.5)) * 0.72;
    let d = length(f - offset);
    let brightness = (rnd.x - threshold) / max(1.0 - threshold, 0.0001);
    let size = mix(0.028, 0.105, brightness * brightness * brightness);
    let core = smoothstep(size, 0.0, d);
    let twinkle = 0.68 + 0.32 * sin(time * (1.2 + rnd.y * 2.8) + rnd.z * 43.0);
    let tint = mix(vec3<f32>(0.62, 0.78, 1.0), vec3<f32>(1.0, 0.82, 0.58), rnd.y);
    return tint * core * twinkle * (1.4 + 3.2 * rnd.z);
}

fn aurora_band(ray : vec3<f32>, time : f32) -> vec3<f32> {
    let az = atan2(ray.x, -ray.z);
    let curtainA = sin(az * 3.4 + sin(az * 8.0 + time * 0.18) * 0.8 + time * 0.06);
    let curtainB = sin(az * 5.7 - time * 0.11 + sin(az * 2.1) * 1.3);
    let streak = smoothstep(0.42, 0.96, curtainA * 0.65 + curtainB * 0.35);
    let vertical = smoothstep(0.015, 0.11, ray.y) * smoothstep(0.46, 0.14, ray.y);
    let shimmer = 0.65 + 0.35 * sin(az * 26.0 + time * 0.6 + ray.y * 30.0);
    let teal = vec3<f32>(0.10, 0.62, 0.64);
    let violet = vec3<f32>(0.42, 0.22, 0.82);
    let hue = mix(teal, violet, smoothstep(-0.2, 0.5, az));
    return hue * streak * vertical * shimmer * 0.42;
}

@fragment
fn fs_main(input : VsOut) -> @location(0) vec4<f32> {
    let tan_x = max(uSky.right_tan.w, 0.001);
    let tan_y = max(uSky.up_tan.w, 0.001);
    let dir = normalize(
        uSky.fwd_time.xyz +
        uSky.right_tan.xyz * (input.ndc.x * tan_x) +
        uSky.up_tan.xyz * (input.ndc.y * tan_y)
    );
    let time = uSky.fwd_time.w;
    let flash = clamp(uSky.cam_pos_flash.w, 0.0, 1.0);
    let pulse = clamp(uSky.params.z, 0.0, 1.0);

    let y = dir.y;
    // Ultra-light backdrop for CPU software rasterizers: gradient + eclipse only, no pow/exp/trig loops.
    if (uSky.params.w > 0.5) {
        let up = clamp(y, 0.0, 1.0);
        let down = clamp(-y, 0.0, 1.0);
        let g = select(0.020 - 0.014 * down, 0.006 + 0.014 * (1.0 - up), y >= 0.0);
        var cheap : vec3<f32> = vec3<f32>(g * 0.42, g * 0.62, g * 1.25 + 0.004);
        let moon_dir = vec3<f32>(-0.0548, 0.0628, -0.9965);
        let c = clamp(dot(dir, moon_dir), -1.0, 1.0);
        let d = sqrt(max(0.0, (1.0 - c) * 2.0));
        let rd = 0.088;
        let disc = 1.0 - smoothstep(rd - 0.007, rd + 0.003, d);
        let rim = smoothstep(rd - 0.030, rd - 0.004, d) * disc;
        let ring = clamp(1.0 - abs(d - rd) * 26.0, 0.0, 1.0);
        let ring2 = ring * ring;
        let halo = clamp(1.0 - d * 2.1, 0.0, 1.0);
        let halo2 = halo * halo;
        let outside = 1.0 - disc;
        cheap = cheap + vec3<f32>(0.95, 0.52, 0.25) * halo2 * (0.20 + 0.10 * flash) * outside;
        cheap = cheap + vec3<f32>(1.55, 0.68, 0.26) * ring2 * (1.05 + 0.55 * flash) * outside;
        let disc_col = vec3<f32>(0.004, 0.004, 0.013) + vec3<f32>(0.60, 0.19, 0.075) * rim * rim * 0.8;
        cheap = mix(cheap, disc_col, disc);
        let horizon = clamp(1.0 - abs(y) * 3.2, 0.0, 1.0);
        cheap = cheap + vec3<f32>(0.50, 0.27, 0.13) * horizon * (0.14 + 0.42 * flash + 0.12 * pulse);
        return vec4<f32>(max(cheap, vec3<f32>(0.0)), 1.0);
    }
    let zenith = vec3<f32>(0.0015, 0.003, 0.012);
    let mid_sky = vec3<f32>(0.004, 0.008, 0.030);
    let horizon = vec3<f32>(0.013, 0.018, 0.052);
    let abyss = vec3<f32>(0.002, 0.003, 0.011);

    var col : vec3<f32>;
    if (y >= 0.0) {
        let t_h = pow(1.0 - clamp(y, 0.0, 1.0), 3.2);
        col = mix(mix(zenith, mid_sky, smoothstep(0.0, 0.46, y)), horizon, t_h);
    } else {
        let depth_fade = pow(1.0 - clamp(-y, 0.0, 1.0), 2.2);
        col = mix(abyss, horizon * 0.55, depth_fade);
    }

    // Drifting nebula veils: restrained teal & violet so the eclipse owns the sky.
    let neb_coord = dir * vec3<f32>(2.4, 3.4, 2.4) + vec3<f32>(3.1, 1.7, time * 0.012);
    let n1 = fbm3(neb_coord);
    let n2 = fbm3(neb_coord * 1.9 + vec3<f32>(8.0, 2.0, 4.0));
    let veil = smoothstep(0.50, 0.86, n1 * 0.68 + n2 * 0.32);
    let band = exp(-pow((y - 0.15) * 6.0, 2.0)) * 0.84 + 0.12;
    let tealNeb = vec3<f32>(0.012, 0.115, 0.19);
    let violetNeb = vec3<f32>(0.075, 0.025, 0.155);
    let nebTint = mix(tealNeb, violetNeb, smoothstep(-0.5, 0.45, dot(dir.xz, vec2<f32>(0.8, 0.6)) + (n2 - 0.5) * 0.8));
    col = col + nebTint * veil * band * (0.62 + pulse * 0.18);

    // Jagged mountain silhouettes framing the horizon.
    let ridge_az = atan2(dir.x, -dir.z);
    let ridge_raw = fbm3(vec3<f32>(ridge_az * 2.15, 5.2, 1.3));
    let ridge_h = 0.012 + 0.055 * pow(clamp(ridge_raw, 0.0, 1.0), 1.30) +
                  0.020 * pow(abs(sin(ridge_az * 11.0 + 1.9)), 8.0);

    // Star fields (two layers, world-stable, gently twinkling).
    let star_mask = smoothstep(ridge_h + 0.004, ridge_h + 0.036, y);
    let stars = (star_layer(dir, 62.0, 0.895, time) * 0.52 + star_layer(dir, 118.0, 0.915, time) * 1.15 + star_layer(dir, 236.0, 0.938, time) * 0.80) * star_mask;
    col = col + stars;

    // Aurora curtains drifting along the horizon.
    col = col + aurora_band(dir, time) * (0.32 + flash * 0.4);

    // Total eclipse: pitch-dark lunar disc, copper rim, molten corona ring and soft halo.
    let moon_dir = normalize(vec3<f32>(-0.055, 0.063, -1.0));
    let c = clamp(dot(dir, moon_dir), -1.0, 1.0);
    let d = sqrt(max(0.0, 2.0 * (1.0 - c)));
    let rd = 0.088;
    let disc = 1.0 - smoothstep(rd - 0.007, rd + 0.003, d);
    let rim = smoothstep(rd - 0.030, rd - 0.004, d) * disc;
    let corona = exp(-pow((d - rd) / 0.013, 2.0));
    let corona_outer = exp(-pow((d - rd - 0.010) / 0.046, 2.0));
    let halo_wide = exp(-pow(d / 0.26, 2.0));
    let halo_mid = exp(-pow((d - rd) / 0.11, 2.0));
    let outside = 1.0 - disc;
    let moon_surface = fbm3(dir * 44.0 + vec3<f32>(4.0, 8.0, 2.0));
    let disc_col = vec3<f32>(0.004, 0.004, 0.013) + vec3<f32>(0.024, 0.009, 0.005) * moon_surface +
                   vec3<f32>(0.60, 0.19, 0.075) * rim * rim * 0.75;
    let warm = mix(vec3<f32>(0.30, 0.10, 0.22), vec3<f32>(0.95, 0.52, 0.25), smoothstep(0.0, 0.55, flash + pulse * 0.35));
    let ring_col = mix(vec3<f32>(2.0, 0.92, 0.32), vec3<f32>(3.6, 2.7, 1.75), smoothstep(rd - 0.014, rd + 0.004, d));
    col = col + warm * (halo_wide * 0.11 + halo_mid * 0.12) * outside * (1.0 + flash * 0.65);
    col = col + vec3<f32>(0.95, 0.44, 0.20) * corona_outer * 0.16 * outside * (1.0 + flash * 0.4);
    col = col + ring_col * corona * (1.35 + flash * 0.9);
    col = mix(col, disc_col, disc);
    col = mix(col, col * vec3<f32>(0.45, 0.42, 0.50), disc);

    // Jagged horizon silhouettes with a thin warm rim, drawn in front of the eclipse.
    if (y > 0.0 && y < ridge_h) {
        let rim_light = exp(-(ridge_h - y) * 130.0);
        let sil = vec3<f32>(0.003, 0.005, 0.014) + vec3<f32>(0.55, 0.25, 0.13) * rim_light * (0.10 + flash * 0.45);
        col = mix(col, sil, smoothstep(ridge_h, ridge_h - 0.004, y));
    }

    // Warm flash and lunar energy pulses spill across the horizon.
    let horizon_glow = exp(-abs(y) * 10.0);
    col = col + vec3<f32>(0.55, 0.30, 0.14) * horizon_glow * flash * 0.50;
    col = col + vec3<f32>(0.06, 0.22, 0.30) * horizon_glow * pulse * 0.20;

    return vec4<f32>(max(col, vec3<f32>(0.0)), 1.0);
}
)WGSL";

} // namespace

VoidResult LunarSkyPass::initialize(rhi::RhiDevice& device) noexcept {
    ubo_ = device.create_buffer(rhi::BufferDesc{
        "LunarSkyUBO",
        sizeof(SkyUniformsGpu),
        static_cast<uint32_t>(rhi::BufferUsage::Uniform) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        {},
        true});
    bgl_ = device.create_bind_group_layout(rhi::BindGroupLayoutDesc{
        "LunarSkyBGL",
        {
            {0, static_cast<uint32_t>(rhi::ShaderVisibility::Fragment), rhi::BindingKind::UniformBuffer,
             sizeof(SkyUniformsGpu)},
        }});
    if (!ubo_ || !bgl_) {
        return make_error(ErrorCode::InternalError, "failed to create LunarSky resources");
    }
    bg_ = device.create_bind_group(rhi::BindGroupDesc{
        "LunarSkyBG", bgl_, {{0, ubo_, 0, sizeof(SkyUniformsGpu), {}, {}}}});
    auto pipe = device.create_pipeline_async(rhi::PipelineDesc{
        "LunarSkyPass",
        kLunarSkyWgsl,
        "vs_main",
        "fs_main",
        "",
        false,
        0x01,
        0,
        {bgl_},
        {},
        rhi::TextureFormat::RGBA16Float,
        false,
        rhi::TextureFormat::Depth32Float,
        false,
        false,
        false,
        false,
        false});
    if (!pipe || !bg_) {
        return make_error(ErrorCode::InternalError, "failed to create LunarSky pipeline");
    }
    pipe_ = *pipe;
    initialized_ = true;
    return {};
}

bool LunarSkyPass::ready(const rhi::RhiDevice& device) const noexcept {
    return initialized_ && device.has_webgpu_device() && device.is_pipeline_ready(pipe_);
}

bool LunarSkyPass::render(rhi::RhiDevice& device,
                          rhi::RhiTextureHandle hdr_target,
                          const render::CameraState& camera,
                          uint32_t width,
                          uint32_t height,
                          float time_sec,
                          float energy_pulse,
                          float flash) noexcept {
    if (!ready(device) || !hdr_target) return false;
    const Vec3 fwd = (camera.target - camera.position).normalized();
    Vec3 right = Vec3::cross(fwd, Vec3{0.0f, 1.0f, 0.0f});
    if (right.length_sq() < 1e-6f) right = {1.0f, 0.0f, 0.0f};
    right = right.normalized();
    const Vec3 up = Vec3::cross(right, fwd).normalized();
    const float aspect = static_cast<float>(std::max(width, 1u)) / static_cast<float>(std::max(height, 1u));
    const float tan_half = std::tan(camera.fov_y_rad * 0.5f);

    SkyUniformsGpu su{};
    su.right_tan[0] = right.x; su.right_tan[1] = right.y; su.right_tan[2] = right.z;
    su.right_tan[3] = std::max(0.15f, tan_half * aspect);
    su.up_tan[0] = up.x; su.up_tan[1] = up.y; su.up_tan[2] = up.z;
    su.up_tan[3] = std::max(0.15f, tan_half);
    su.fwd_time[0] = fwd.x; su.fwd_time[1] = fwd.y; su.fwd_time[2] = fwd.z;
    su.fwd_time[3] = time_sec;
    su.cam_pos_flash[0] = camera.position.x;
    su.cam_pos_flash[1] = camera.position.y;
    su.cam_pos_flash[2] = camera.position.z;
    su.cam_pos_flash[3] = flash;
    su.params[0] = static_cast<float>(width);
    su.params[1] = static_cast<float>(height);
    su.params[2] = energy_pulse;
    su.params[3] = device.capabilities().is_software_adapter() ? 1.0f : 0.0f;
    (void)device.write_buffer(ubo_, 0, std::as_bytes(std::span{&su, 1}));

    rhi::RenderPassSubmitDesc pd{};
    pd.pipeline = pipe_;
    pd.bind_groups = {bg_};
    pd.index_count = 3;
    pd.instance_count = 1;
    pd.color_target = hdr_target;
    pd.depth_target = {};
    pd.clear_color = true;
    pd.clear_rgba[0] = 0.008f;
    pd.clear_rgba[1] = 0.012f;
    pd.clear_rgba[2] = 0.032f;
    pd.clear_rgba[3] = 1.0f;
    (void)device.submit_render_pass(pd);
    return true;
}

} // namespace moonlite::lunar_loom
