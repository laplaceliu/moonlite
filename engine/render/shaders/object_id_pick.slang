// MoonLite Object-ID GPU Picking Shader (Slang -> WGSL)

struct PickUniforms {
    float4x4 viewProj;
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere; // w = radius; entity_bits packed in uint via instanceEntityIds
    float4 colorRoughness;
    float4 emissiveMetal;
    float4 extraParams;
};

struct PickVarying {
    float4 clipPos : SV_Position;
    nointerpolation uint entityBits : TEXCOORD0;
};

[[vk::binding(0, 0)]] ConstantBuffer<PickUniforms> uPick;
[[vk::binding(0, 1)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(1, 1)]] StructuredBuffer<uint> visibleIndices;
[[vk::binding(2, 1)]] StructuredBuffer<uint> instanceEntityIds;

[shader("vertex")]
PickVarying vs_main(float3 position : POSITION, float3 normal : NORMAL, float2 uv : TEXCOORD0, uint instanceId : SV_InstanceID) {
    PickVarying out;
    uint realIdx = visibleIndices[instanceId];
    float4 wp = mul(instances[realIdx].worldMatrix, float4(position, 1.0));
    out.clipPos = mul(uPick.viewProj, wp);
    out.entityBits = instanceEntityIds[realIdx];
    return out;
}

[shader("fragment")]
uint fs_main(PickVarying input) : SV_Target0 {
    return input.entityBits;
}
