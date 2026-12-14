// MoonLite Equirectangular IBL Skybox Pass (Slang -> WGSL)

struct FrameGlobals {
    float4x4 viewProj;
    float4x4 viewMat;
    float4x4 shadowViewProj[4];
    float4 cascadeSplits;
    float4 cameraPosTime;
    float4 lightDirInt;
    float4 lightColor;     // w = ibl strength
    uint4 screenCluster;   // x = width, y = height
    float4 clipNearFar;
};

[[vk::binding(0, 0)]] ConstantBuffer<FrameGlobals> uFrame;
[[vk::binding(3, 0)]] Texture2D<float4> iblEnvMap;
[[vk::binding(4, 0)]] SamplerState envSampler;

struct VsOut {
    float4 clipPos : SV_Position;
    float2 ndc     : TEXCOORD0;
};

[shader("vertex")]
VsOut vs_main(uint vid : SV_VertexID) {
    float2 pos[3] = {
        float2(-1.0, -1.0),
        float2( 3.0, -1.0),
        float2(-1.0,  3.0)
    };
    VsOut o;
    o.ndc = pos[vid];
    o.clipPos = float4(pos[vid], 1.0, 1.0); // render at far plane depth = 1.0
    return o;
}

static const float PI = 3.14159265359;

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float aspect = float(max(uFrame.screenCluster.x, 1u)) / float(max(uFrame.screenCluster.y, 1u));
    float tanHalfFov = 0.57735027; // tan(30 deg)
    float3 viewDir = normalize(float3(input.ndc.x * aspect * tanHalfFov, input.ndc.y * tanHalfFov, -1.0));
    // Transpose of upper-left 3x3 viewMat transforms view-space ray to world-space ray
    float3 right   = float3(uFrame.viewMat[0][0], uFrame.viewMat[0][1], uFrame.viewMat[0][2]);
    float3 up      = float3(uFrame.viewMat[1][0], uFrame.viewMat[1][1], uFrame.viewMat[1][2]);
    float3 back    = float3(uFrame.viewMat[2][0], uFrame.viewMat[2][1], uFrame.viewMat[2][2]);
    float3 worldDir = normalize(right * viewDir.x + up * viewDir.y + back * viewDir.z);

    float phi = atan2(worldDir.z, worldDir.x);
    float theta = asin(clamp(worldDir.y, -1.0, 1.0));
    float2 uv = float2(phi / (2.0 * PI) + 0.5, 0.5 - theta / PI);
    float3 sky = iblEnvMap.Sample(envSampler, uv).rgb * max(0.25, uFrame.lightColor.w);
    return float4(sky, 1.0);
}
