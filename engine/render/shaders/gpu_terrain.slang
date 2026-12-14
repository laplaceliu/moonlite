// MoonLite CDLOD Continuous-LOD Open-World Terrain Shader (Slang -> WGSL)

struct TerrainUniforms {
    float4x4 viewProj;
    float4 cameraPosTime;   // xyz = camPos, w = time
    float4 sunDirInt;       // xyz = dir toward sun, w = sun intensity
    float4 sunColor;        // rgb = sun color, w = waterLevel
    float4 fogColor;        // rgb = horizon fog color, w = fogDensity
    float4 mapParams;       // x = worldSize (1024), y = gridDim (256), z = patchGridRes (16), w = heightScale
};

struct TerrainPatch {
    float4 originSizeMorph; // xy = world XZ min corner, z = patch world size, w = morphFactor (0..1)
    float4 lodInfo;         // x = lodLevel, yzw = reserved
};

[[vk::binding(0, 0)]] ConstantBuffer<TerrainUniforms> uTerrain;
[[vk::binding(1, 0)]] StructuredBuffer<float> heightmap;
[[vk::binding(2, 0)]] StructuredBuffer<TerrainPatch> patches;

struct VsIn {
    float2 gridUv     : POSITION; // integer grid coords 0..patchGridRes
    uint   instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float  lodLevel : TEXCOORD2;
};

float sample_h(float2 worldXZ) {
    float worldSize = uTerrain.mapParams.x;
    float dim = uTerrain.mapParams.y;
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
    TerrainPatch patch = patches[input.instanceId];
    float res = max(2.0, uTerrain.mapParams.z);
    float morph = clamp(patch.originSizeMorph.w, 0.0, 1.0);

    // CDLOD vertex morphing: smoothly snap odd grid vertices to parent even grid positions
    float2 g = input.gridUv;
    float2 fracOdd = frac(g * 0.5) * 2.0; // 0 for even, 1 for odd
    float2 morphedG = g - fracOdd * morph;

    float2 worldXZ = patch.originSizeMorph.xy + (morphedG / res) * patch.originSizeMorph.z;
    float h = sample_h(worldXZ);

    // Finite-difference normal from heightmap
    float eps = max(2.0, patch.originSizeMorph.z / res);
    float hL = sample_h(worldXZ - float2(eps, 0.0));
    float hR = sample_h(worldXZ + float2(eps, 0.0));
    float hD = sample_h(worldXZ - float2(0.0, eps));
    float hU = sample_h(worldXZ + float2(0.0, eps));
    float3 nrm = normalize(float3(hL - hR, 2.0 * eps, hD - hU));

    VsOut o;
    o.worldPos = float3(worldXZ.x, h, worldXZ.y);
    o.worldNrm = nrm;
    o.clipPos = mul(uTerrain.viewProj, float4(o.worldPos, 1.0));
    o.lodLevel = patch.lodInfo.x;
    return o;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 L = normalize(uTerrain.sunDirInt.xyz);
    float3 V = normalize(uTerrain.cameraPosTime.xyz - input.worldPos);
    float h = input.worldPos.y;
    float waterLvl = uTerrain.sunColor.w;
    float slope = 1.0 - clamp(N.y, 0.0, 1.0);

    // Procedural multi-biome terrain albedo (sand -> lush meadow -> limestone cliff -> highland stone)
    float detail = 0.06 * sin(input.worldPos.x * 0.37) * cos(input.worldPos.z * 0.41) +
                   0.04 * sin((input.worldPos.x + input.worldPos.z) * 0.13);

    float3 sandCol   = float3(0.76, 0.69, 0.52) + detail * 0.5;
    float3 grassCol  = float3(0.16, 0.42, 0.17) + float3(detail * 0.4, detail * 0.8, detail * 0.2);
    float3 rockCol   = float3(0.36, 0.35, 0.34) + detail * 0.6;
    float3 peakCol   = float3(0.72, 0.74, 0.78) + detail * 0.3;

    float beachBlend = smoothstep(waterLvl + 0.5, waterLvl + 4.5, h);
    float3 albedo = lerp(sandCol, grassCol, beachBlend);
    float cliffBlend = smoothstep(0.18, 0.48, slope);
    albedo = lerp(albedo, rockCol, cliffBlend);
    float peakBlend = smoothstep(72.0, 108.0, h) * (1.0 - cliffBlend * 0.5);
    albedo = lerp(albedo, peakCol, peakBlend);

    // Stylized PBR diffuse + subtle specular + sky hemisphere ambient
    float ndotl = max(dot(N, L), 0.0);
    float3 H = normalize(L + V);
    float spec = pow(max(dot(N, H), 0.0), 24.0) * (0.08 + 0.18 * (1.0 - beachBlend));

    float sunElev = clamp(L.y * 2.5 + 0.2, 0.05, 1.0);
    float3 skyAmb = lerp(float3(0.12, 0.15, 0.24), float3(0.28, 0.42, 0.62), sunElev);
    float3 groundAmb = float3(0.10, 0.12, 0.09) * sunElev;
    float3 ambient = lerp(groundAmb, skyAmb, N.y * 0.5 + 0.5) * albedo;

    float3 direct = (albedo * ndotl + float3(spec, spec, spec)) * uTerrain.sunColor.rgb * uTerrain.sunDirInt.w;
    float3 lit = ambient + direct;

    // Aerial perspective distance fog blending smoothly into horizon sky
    float dist = length(uTerrain.cameraPosTime.xyz - input.worldPos);
    float fogFactor = 1.0 - exp(-dist * uTerrain.fogColor.w);
    fogFactor = clamp(fogFactor, 0.0, 0.92);
    float3 finalCol = lerp(lit, uTerrain.fogColor.rgb, fogFactor);
    return float4(finalCol, 1.0);
}
