// MoonLite GPU-Driven Foliage Frustum + Distance-LOD Culling Compute Shader (Slang -> WGSL)

struct FoliageCullUniforms {
    float4 frustumPlanes[6];
    float4 cullCamPosDist;   // xyz = culling camera pos (supports Freeze Culling Camera!), w = maxDist
    float4 playerPosRadius;  // xyz = player world pos, w = bendRadius
    float4 windTime;         // xy = windDir, z = windStrength, w = time
    uint4  counts;           // x = totalTufts, y = indexCountPerTuft, z = lodNearDist, w = reserved
};

struct FoliageInstance {
    float4 posScale;   // xyz = world root pos, w = scale
    float4 rotTint;    // x = yawRad, y = phaseSeed, z = heightScale, w = colorTint (0..1)
};

struct VisibleFoliage {
    float4 posScale;   // xyz = world root pos, w = scale
    float4 bendTint;   // xy = player/wake bend XZ, z = yawRad, w = colorTint
};

struct DrawIndexedIndirectArgs {
    uint indexCount;
    Atomic<uint> instanceCount;
    uint firstIndex;
    int  baseVertex;
    uint firstInstance;
};

[[vk::binding(0, 0)]] ConstantBuffer<FoliageCullUniforms> uCull;
[[vk::binding(1, 0)]] StructuredBuffer<FoliageInstance> allFoliage;
[[vk::binding(2, 0)]] RWStructuredBuffer<VisibleFoliage> visibleFoliage;
[[vk::binding(3, 0)]] RWStructuredBuffer<DrawIndexedIndirectArgs> indirectOut;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uCull.counts.x) return;

    FoliageInstance inst = allFoliage[idx];
    float3 pos = inst.posScale.xyz;
    float radius = max(1.2, inst.posScale.w * 2.0);

    // 1. Distance culling & smooth hash-based LOD thinning (eliminates popping)
    float3 toCam = pos - uCull.cullCamPosDist.xyz;
    float dist = length(toCam);
    float maxDist = max(40.0, uCull.cullCamPosDist.w);
    if (dist > maxDist) return;

    float lodNear = max(18.0, float(uCull.counts.z));
    if (dist > lodNear) {
        float keepProb = 1.0 - clamp((dist - lodNear) / max(1.0, maxDist - lodNear), 0.0, 0.92);
        if (inst.rotTint.y > keepProb) return;
    }

    // 2. Frustum culling against the (optionally frozen!) culling frustum planes
    for (int p = 0; p < 6; ++p) {
        float4 pl = uCull.frustumPlanes[p];
        if (dot(pl.xyz, pos) + pl.w < -radius) {
            return;
        }
    }

    // 3. Real-time player footstep / low-altitude glider wake grass bending
    float2 bend = float2(0.0, 0.0);
    float3 dPlayer = pos - uCull.playerPosRadius.xyz;
    float bendR = max(0.5, uCull.playerPosRadius.w);
    float pDist = length(dPlayer);
    if (pDist < bendR && pDist > 0.001) {
        float strength = pow(1.0 - pDist / bendR, 1.5);
        float2 away = normalize(dPlayer.xz + float2(0.0001, 0.0001));
        bend = away * strength * 1.45;
    }

    uint outIdx = indirectOut[0].instanceCount.add(1u);
    VisibleFoliage vf;
    vf.posScale = inst.posScale;
    vf.bendTint = float4(bend.x, bend.y, inst.rotTint.x, inst.rotTint.w);
    visibleFoliage[outIdx] = vf;
}
