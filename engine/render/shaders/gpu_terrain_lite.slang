// MoonLite CDLOD Terrain Shader — lightweight fragment variant for CPU software rasterizers.
// Keeps the exact same vertex displacement/normal path but drops procedural detail and specular math.

struct TerrainUniforms {
    float4x4 viewProj;
    float4 cameraPosTime;
    float4 sunDirInt;
    float4 sunColor;
    float4 fogColor;
    float4 mapParams;
};

struct TerrainPatch {
    float4 originSizeMorph;
    float4 lodInfo;
};

[[vk::binding(0, 0)]] ConstantBuffer<TerrainUniforms> uTerrain;
[[vk::binding(1, 0)]] StructuredBuffer<float> heightmap;
[[vk::binding(2, 0)]] StructuredBuffer<TerrainPatch> patches;

struct VsIn {
    float2 gridUv     : POSITION;
    uint   instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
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
    float2 g = input.gridUv;
    float2 fracOdd = frac(g * 0.5) * 2.0;
    float2 morphedG = g - fracOdd * morph;
    float2 worldXZ = patch.originSizeMorph.xy + (morphedG / res) * patch.originSizeMorph.z;
    float h = sample_h(worldXZ);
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
    return o;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 L = normalize(uTerrain.sunDirInt.xyz);
    float h = input.worldPos.y;
    float waterLvl = uTerrain.sunColor.w;
    float slope = 1.0 - clamp(N.y, 0.0, 1.0);
    float3 sandCol  = float3(0.76, 0.69, 0.52);
    float3 grassCol = float3(0.16, 0.42, 0.17);
    float3 rockCol  = float3(0.36, 0.35, 0.34);
    float3 peakCol  = float3(0.72, 0.74, 0.78);
    float3 albedo = lerp(sandCol, grassCol, smoothstep(waterLvl + 0.5, waterLvl + 4.5, h));
    albedo = lerp(albedo, rockCol, smoothstep(0.18, 0.48, slope));
    albedo = lerp(albedo, peakCol, smoothstep(72.0, 108.0, h));
    float ndotl = max(dot(N, L), 0.0);
    float3 lit = albedo * (float3(0.20, 0.26, 0.36) + uTerrain.sunColor.rgb * uTerrain.sunDirInt.w * ndotl);
    float dist = length(uTerrain.cameraPosTime.xyz - input.worldPos);
    float fogFactor = clamp(1.0 - exp(-dist * uTerrain.fogColor.w), 0.0, 0.92);
    return float4(lerp(lit, uTerrain.fogColor.rgb, fogFactor), 1.0);
}
