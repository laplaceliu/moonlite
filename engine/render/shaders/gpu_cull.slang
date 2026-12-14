// MoonLite GPU Frustum Culling Compute Shader (Slang -> WGSL)

struct CullUniforms {
    float4 frustumPlanes[6];
    uint instanceCount;
    uint indexCount;
    uint _pad0;
    uint _pad1;
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere; // xyz = center offset, w = radius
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

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uCull.instanceCount) {
        return;
    }

    InstanceInput inst = instances[idx];
    float3 worldCenter = mul(inst.worldMatrix, float4(inst.boundingSphere.xyz, 1.0)).xyz;
    float radius = inst.boundingSphere.w;

    bool visible = true;
    for (int p = 0; p < 6; ++p) {
        float dist = dot(uCull.frustumPlanes[p].xyz, worldCenter) + uCull.frustumPlanes[p].w;
        if (dist < -radius) {
            visible = false;
        }
    }

    if (idx == 0) {
        indirectOut[0].indexCount = uCull.indexCount;
        indirectOut[0].instanceCount.store(0);
        indirectOut[0].firstIndex = 0;
        indirectOut[0].baseVertex = 0;
        indirectOut[0].firstInstance = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (visible) {
        uint slot = indirectOut[0].instanceCount.add(1);
        visibleIndices[slot] = idx;
    }
}
