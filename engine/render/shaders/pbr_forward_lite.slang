// MoonLite Lightweight Forward Shader for CPU software rasterizers (SwiftShader / llvmpipe).
// Uses the same FrameGlobals / InstanceInput layouts and bind group layout as pbr_forward.slang,
// but shades with a compact directional + hemisphere ambient model (no IBL/shadow/cluster/texture
// sampling) so the software JIT produces a tiny, fill-rate friendly fragment shader.

struct FrameGlobals {
    float4x4 viewProj;
    float4x4 viewMat;
    float4x4 shadowViewProj[4];
    float4x4 spotViewProj[8];
    float4 cascadeSplits;
    float4 cameraPosTime;
    float4 lightDirInt;
    float4 lightColor;
    uint4 screenCluster;
    float4 clipNearFar;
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

struct VertexOutput {
    float4 clipPos        : SV_Position;
    float3 worldPos       : TEXCOORD0;
    float3 worldNrm       : TEXCOORD1;
    float4 colorRoughness : TEXCOORD2;
    float4 emissiveMetal  : TEXCOORD3;
    float  alpha          : TEXCOORD4;
};

[[vk::binding(0, 0)]] ConstantBuffer<FrameGlobals> uFrame;
[[vk::binding(0, 2)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(1, 2)]] StructuredBuffer<uint> visibleIndices;
[[vk::binding(4, 2)]] StructuredBuffer<float4x4> boneMatrices;

[shader("vertex")]
VertexOutput vs_main(VertexInput input) {
    VertexOutput out;
    uint realIdx = (input.instanceId < 2048u) ? visibleIndices[input.instanceId] : (input.instanceId - 2048u);
    InstanceInput inst = instances[realIdx];
    float4x4 model = inst.worldMatrix;
    if (inst.extraParams.y > 0.5) {
        uint boneIdx = min(255u, uint(inst.extraParams.y));
        model = mul(model, boneMatrices[boneIdx]);
    }
    float4 wp = mul(model, float4(input.position, 1.0));
    float3 wn = mul((float3x3)model, input.normal);
    out.worldPos = wp.xyz;
    out.worldNrm = normalize(wn);
    out.clipPos = mul(uFrame.viewProj, wp);
    out.colorRoughness = inst.colorRoughness;
    out.emissiveMetal = inst.emissiveMetal;
    out.alpha = clamp(inst.extraParams.x, 0.0, 1.0);
    return out;
}

[shader("fragment")]
float4 fs_main(VertexOutput input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 L = normalize(uFrame.lightDirInt.xyz);
    float3 albedo = input.colorRoughness.rgb;
    float ndotl = max(dot(N, L), 0.0);
    float3 lightCol = uFrame.lightColor.rgb * uFrame.lightDirInt.w;

    // Hemisphere ambient + Lambert diffuse + metallic sky sheen: compact, no texture/shadow sampling.
    float hemi = clamp(N.y * 0.5 + 0.5, 0.0, 1.0);
    float metallic = clamp(input.emissiveMetal.a, 0.0, 1.0);
    float3 ambLo = float3(0.070, 0.085, 0.140);
    float3 ambHi = float3(0.230, 0.260, 0.330);
    float3 ambient = albedo * lerp(ambLo, ambHi, hemi) * 1.55;
    float3 diffuse = albedo * (1.0 - metallic * 0.40) * lightCol * (ndotl * 1.10 + 0.10);
    float3 sheen = lerp(float3(0.018, 0.032, 0.065), float3(0.095, 0.125, 0.195), hemi) * metallic * (0.45 + 0.55 * ndotl);
    // Emissive materials keep their authored HDR glow even without bloom.
    float3 emissive = input.emissiveMetal.rgb * 1.15;
    return float4(ambient + diffuse + sheen + emissive, input.alpha);
}
