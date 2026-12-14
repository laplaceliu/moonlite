// MoonLite GPU Frustum + Hi-Z Occlusion Culling Compute Shader (Slang -> WGSL)

struct CullUniforms {
    float4 frustumPlanes[6];
    float4x4 viewProj;
    uint instanceCount;
    uint indexCount;
    uint hizEnabled;
    uint hizWidth;
    uint hizHeight;
    uint _pad0;
    uint _pad1;
    uint _pad2;
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere; // xyz = center offset, w = radius
    float4 colorRoughness; // rgb = baseColor, a = roughness
    float4 emissiveMetal;  // rgb = HDR emissive, a = metallic
    float4 extraParams;    // x = alpha, y = boneIndex
};

struct DrawIndexedIndirectArgs {
    uint indexCount;
    Atomic<uint> instanceCount;
    uint firstIndex;
    int baseVertex;
    uint firstInstance;
};

[[vk::binding(0, 0)]] ConstantBuffer<CullUniforms> uCull;
[[vk::binding(1, 0)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(2, 0)]] RWStructuredBuffer<DrawIndexedIndirectArgs> indirectOut;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> visibleIndices;
[[vk::binding(4, 0)]] StructuredBuffer<float> hizDepth;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uCull.instanceCount) {
        return;
    }

    InstanceInput inst = instances[idx];
    if (inst.extraParams.x < 0.99) {
        return;
    }
    float3 worldCenter = mul(inst.worldMatrix, float4(inst.boundingSphere.xyz, 1.0)).xyz;
    float radius = inst.boundingSphere.w;

    bool visible = true;
    for (int p = 0; p < 6; ++p) {
        float dist = dot(uCull.frustumPlanes[p].xyz, worldCenter) + uCull.frustumPlanes[p].w;
        if (dist < -radius) {
            visible = false;
        }
    }

    // Optional Hi-Z conservative depth pyramid occlusion test
    if (visible && uCull.hizEnabled > 0u && uCull.hizWidth > 0u && uCull.hizHeight > 0u) {
        float4 clipCenter = mul(uCull.viewProj, float4(worldCenter, 1.0));
        if (clipCenter.w > radius) {
            float3 ndc = clipCenter.xyz / clipCenter.w;
            float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0) {
                uint hx = min(uCull.hizWidth - 1u, uint(uv.x * float(uCull.hizWidth)));
                uint hy = min(uCull.hizHeight - 1u, uint(uv.y * float(uCull.hizHeight)));
                float occluderZ = hizDepth[hy * uCull.hizWidth + hx];
                // Conservative near-side depth bound of sphere
                float sphereMinZ = clamp((clipCenter.z - radius * 0.25) / max(0.001, clipCenter.w), 0.0, 1.0);
                if (sphereMinZ > occluderZ + 0.005) {
                    visible = false;
                }
            }
        }
    }

    if (visible) {
        uint slot = indirectOut[0].instanceCount.add(1);
        visibleIndices[slot] = idx;
    }
}
