// MoonLite Ocean / Lagoon Water Shader — lightweight variant for CPU software rasterizers.
// Single Gerstner wave + depth absorption + Fresnel + sun highlight, no caustics/wakes/ripple loops.

struct WaterUniforms {
    float4x4 viewProj;
    float4 cameraPosTime;
    float4 sunDirInt;
    float4 sunColor;
    float4 windParams;
    float4 mapFog;
    float4 wakePoints[8];
};

[[vk::binding(0, 0)]] ConstantBuffer<WaterUniforms> uWater;
[[vk::binding(1, 0)]] StructuredBuffer<float> heightmap;

struct VsIn {
    float2 uv : POSITION;
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
};

float sample_terrain_h(float2 worldXZ) {
    float worldSize = uWater.windParams.w;
    float dim = uWater.mapFog.w;
    float2 uv = clamp((worldXZ / worldSize) + 0.5, float2(0.0, 0.0), float2(0.999, 0.999));
    float2 f = uv * (dim - 1.0);
    uint2 p0 = uint2(floor(f));
    uint2 p1 = min(p0 + uint2(1u, 1u), uint2(uint(dim) - 1u, uint(dim) - 1u));
    float2 t = frac(f);
    uint stride = uint(dim);
    float h00 = heightmap[p0.y * stride + p0.x];
    float h10 = heightmap[p0.y * stride + p1.x];
    float h01 = heightmap[p1.y * stride + p0.x];
    float h11 = heightmap[p1.y * stride + p1.x];
    return lerp(lerp(h00, h10, t.x), lerp(h01, h11, t.x), t.y);
}

[shader("vertex")]
VsOut vs_main(VsIn input) {
    float worldSize = uWater.windParams.w * 1.6;
    float2 xz = (input.uv - 0.5) * worldSize;
    float t = uWater.cameraPosTime.w;
    float windStr = max(0.2, uWater.windParams.z);
    float2 wDir = normalize(uWater.windParams.xy + float2(0.001, 0.0));
    float amp = 0.24 * windStr;
    float phase = dot(xz, wDir) * 0.09 + t * 1.8;
    float h = amp * sin(phase);
    float grad = amp * cos(phase) * 0.09;
    float3 wp = float3(xz.x, uWater.sunColor.w + h, xz.y);
    VsOut o;
    o.worldPos = wp;
    o.worldNrm = normalize(float3(-wDir.x * grad, 1.0, -wDir.y * grad));
    o.clipPos = mul(uWater.viewProj, float4(wp, 1.0));
    return o;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 wp = input.worldPos;
    float terrainH = sample_terrain_h(wp.xz);
    float depth = max(0.0, wp.y - terrainH);
    float depthFactor = 1.0 - exp(-depth * 0.16);
    float3 waterBody = lerp(float3(0.10, 0.64, 0.68), float3(0.02, 0.14, 0.30), depthFactor);

    float3 V = normalize(uWater.cameraPosTime.xyz - wp);
    float3 N = normalize(input.worldNrm);
    float ndotv = max(dot(N, V), 0.0);
    float f1 = 1.0 - ndotv;
    float f2 = f1 * f1;
    float fresnel = f2 * f2;
    float3 skyRefl = uWater.mapFog.rgb * 1.12;
    float3 col = lerp(waterBody, skyRefl, clamp(fresnel * 0.85 + 0.08, 0.0, 0.92));

    float3 L = normalize(uWater.sunDirInt.xyz);
    float3 H = normalize(L + V);
    float ndoth = max(dot(N, H), 0.0);
    float h2 = ndoth * ndoth;
    float h4 = h2 * h2;
    float h8 = h4 * h4;
    float spec = (h8 * h8) * 1.8;
    col += uWater.sunColor.rgb * uWater.sunDirInt.w * spec;

    float dist = length(uWater.cameraPosTime.xyz - wp);
    float fog = clamp(1.0 - exp(-dist * 0.0014), 0.0, 0.90);
    col = lerp(col, uWater.mapFog.rgb, fog);
    float alpha = clamp(0.50 + depthFactor * 0.44, 0.40, 0.95);
    return float4(col, alpha);
}
