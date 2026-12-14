// MoonLite Stylized/Realistic Ocean & Lagoon Water Shader (Gerstner Waves + Depth Absorption + Caustics + Shore Foam + Glider Wake)

struct WaterUniforms {
    float4x4 viewProj;
    float4 cameraPosTime;   // xyz = camPos, w = time
    float4 sunDirInt;       // xyz = dir toward sun, w = sun intensity
    float4 sunColor;        // rgb = sun color, w = waterLevel
    float4 windParams;      // xy = windDir, z = windStrength, w = worldSize (1024)
    float4 mapFog;          // rgb = horizon fog color, w = heightmapDim (256)
    float4 wakePoints[8];   // xy = worldXZ, z = age (sec, <0 inactive), w = intensity
};

[[vk::binding(0, 0)]] ConstantBuffer<WaterUniforms> uWater;
[[vk::binding(1, 0)]] StructuredBuffer<float> heightmap;

struct VsIn {
    float2 uv : POSITION; // 0..1 across ocean mesh
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float  waveCrest : TEXCOORD2;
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

    // 4-wave Gerstner displacement
    float2 d0 = wDir;
    float2 d1 = normalize(float2(wDir.x * 0.8 - wDir.y * 0.6, wDir.x * 0.6 + wDir.y * 0.8));
    float2 d2 = normalize(float2(-wDir.y, wDir.x));
    float2 d3 = normalize(float2(wDir.x * 0.5 + wDir.y * 0.86, -wDir.x * 0.86 + wDir.y * 0.5));

    float amp = 0.28 * windStr;
    float p0 = dot(xz, d0) * 0.09 + t * 1.8;
    float p1 = dot(xz, d1) * 0.15 + t * 2.3;
    float p2 = dot(xz, d2) * 0.24 + t * 2.9;
    float p3 = dot(xz, d3) * 0.38 + t * 3.6;

    float h = amp * (sin(p0) * 0.55 + sin(p1) * 0.28 + sin(p2) * 0.12 + sin(p3) * 0.06);
    float2 grad = amp * (
        d0 * (cos(p0) * 0.09 * 0.55) +
        d1 * (cos(p1) * 0.15 * 0.28) +
        d2 * (cos(p2) * 0.24 * 0.12) +
        d3 * (cos(p3) * 0.38 * 0.06)
    );

    float3 wp = float3(xz.x, uWater.sunColor.w + h, xz.y);
    VsOut o;
    o.worldPos = wp;
    o.worldNrm = normalize(float3(-grad.x, 1.0, -grad.y));
    o.clipPos = mul(uWater.viewProj, float4(wp, 1.0));
    o.waveCrest = clamp(h / max(0.15, amp), -1.0, 1.0);
    return o;
}

float eval_caustics(float2 p, float t) {
    float c1 = sin(p.x * 1.15 + t * 1.7 + cos(p.y * 0.95 - t * 1.3));
    float c2 = cos(p.x * 0.85 - t * 1.4 + sin(p.y * 1.25 + t * 1.9));
    return pow(clamp((c1 * c2) * 0.5 + 0.5, 0.0, 1.0), 3.0);
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 wp = input.worldPos;
    float t = uWater.cameraPosTime.w;
    float terrainH = sample_terrain_h(wp.xz);
    float depth = max(0.0, wp.y - terrainH);

    // Fine animated ripple normal perturbation
    float ripX = sin(wp.x * 1.4 + t * 2.8) * cos(wp.z * 1.1 - t * 2.1) * 0.06;
    float ripZ = cos(wp.x * 1.2 - t * 2.4) * sin(wp.z * 1.5 + t * 2.6) * 0.06;
    float3 N = normalize(input.worldNrm + float3(ripX, 0.0, ripZ));
    float3 V = normalize(uWater.cameraPosTime.xyz - wp);
    float3 L = normalize(uWater.sunDirInt.xyz);
    float3 H = normalize(L + V);

    // Depth-based water absorption (shallow turquoise -> deep ocean sapphire)
    float3 shallowCol = float3(0.10, 0.64, 0.68);
    float3 deepCol    = float3(0.02, 0.14, 0.30);
    float depthFactor = 1.0 - exp(-depth * 0.16);
    float3 waterBody = lerp(shallowCol, deepCol, depthFactor);

    // Underwater caustics visible in shallow lagoon (Shattered Mirror Bay)
    float caustics = eval_caustics(wp.xz * 0.65, t) * exp(-depth * 0.25) * max(0.2, L.y + 0.3);
    waterBody += float3(0.32, 0.62, 0.68) * caustics * 0.65;

    // Fresnel sky reflection + crisp sun specular glint
    float fresnel = pow(1.0 - max(dot(N, V), 0.0), 4.0);
    float3 skyRefl = uWater.mapFog.rgb * 1.15;
    float spec = pow(max(dot(N, H), 0.0), 120.0) * 2.2;
    float3 col = lerp(waterBody, skyRefl, clamp(fresnel * 0.85 + 0.08, 0.0, 0.92));
    col += uWater.sunColor.rgb * uWater.sunDirInt.w * spec;

    // Shoreline foam where water meets beach/cliffs + crest whitecaps
    float shoreWave = sin(depth * 5.0 - t * 3.2) * 0.5 + 0.5;
    float shoreFoam = smoothstep(1.6, 0.15, depth) * (0.55 + 0.45 * shoreWave);
    float crestFoam = smoothstep(0.55, 0.95, input.waveCrest) * 0.28 * clamp(uWater.windParams.z * 0.5, 0.0, 1.0);

    // Real-time Glider Wake ripples from ring buffer
    float wakeFoam = 0.0;
    for (int i = 0; i < 8; ++i) {
        float4 wk = uWater.wakePoints[i];
        if (wk.z >= 0.0 && wk.w > 0.01) {
            float d = length(wp.xz - wk.xy);
            float ringR = 1.2 + wk.z * 5.5;
            float ring = exp(-pow((d - ringR) * 0.95, 2.0));
            float fade = exp(-wk.z * 1.1) * wk.w;
            wakeFoam += ring * fade;
        }
    }
    float totalFoam = clamp(shoreFoam + crestFoam + wakeFoam * 1.2, 0.0, 1.0);
    col = lerp(col, float3(0.95, 0.98, 1.0), totalFoam * 0.88);

    // Aerial perspective fog
    float dist = length(uWater.cameraPosTime.xyz - wp);
    float fog = clamp(1.0 - exp(-dist * 0.0014), 0.0, 0.90);
    col = lerp(col, uWater.mapFog.rgb, fog);

    float alpha = clamp(0.45 + depthFactor * 0.52 + totalFoam * 0.45, 0.35, 0.98);
    return float4(col, alpha);
}
