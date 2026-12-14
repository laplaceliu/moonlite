// MoonLite Depth Pre-Pass & Cascaded Shadow Atlas Vertex Shader (Slang -> WGSL)

struct DepthPassUniforms {
    float4x4 viewProj;
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere;
    float4 colorRoughness;
    float4 emissiveMetal;
    float4 extraParams;
};

struct VertexInput {
    float3 position   : POSITION;
    float3 normal     : NORMAL;
    float2 uv         : TEXCOORD0;
    uint   instanceId : SV_InstanceID;
};

[[vk::binding(0, 0)]] ConstantBuffer<DepthPassUniforms> uDepthPass;
[[vk::binding(0, 1)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(1, 1)]] StructuredBuffer<uint> visibleIndices;

[shader("vertex")]
float4 vs_main(VertexInput input) : SV_Position {
    uint realIdx = visibleIndices[input.instanceId];
    float4x4 model = instances[realIdx].worldMatrix;
    float4 wp = mul(model, float4(input.position, 1.0));
    return mul(uDepthPass.viewProj, wp);
}
