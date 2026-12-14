// MoonLite GPU Geometric Bullet-Hell Instanced HDR Renderer

struct BulletRenderUniforms {
    float4x4 viewProj;
    float4 camRight;
    float4 camUp;
};

struct BulletData {
    float4 posLife;
    float4 velRadius;
    float4 colorKind;
};

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : TEXCOORD1;
};

[[vk::binding(0, 0)]] ConstantBuffer<BulletRenderUniforms> uRender;
[[vk::binding(1, 0)]] StructuredBuffer<BulletData> bullets;

[shader("vertex")]
VsOut vs_main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    VsOut out;
    BulletData b = bullets[instanceId];
    if (b.posLife.w <= 0.0) {
        out.clipPos = float4(2.0, 2.0, 2.0, 1.0);
        out.uv = float2(0.0, 0.0);
        out.color = float4(0.0, 0.0, 0.0, 0.0);
        return out;
    }

    const float2 corners[6] = {
        float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
        float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)
    };
    float2 c = corners[vertexId % 6u];
    float sz = max(0.18, b.velRadius.w * 1.45);
    float3 wp = b.posLife.xyz + uRender.camRight.xyz * (c.x * sz) + uRender.camUp.xyz * (c.y * sz);

    out.clipPos = mul(uRender.viewProj, float4(wp, 1.0));
    out.uv = c;
    out.color = float4(b.colorKind.rgb * 2.2, 1.0);
    return out;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    // Crisp glowing geometric diamond + bright white-hot core
    float d = abs(input.uv.x) + abs(input.uv.y);
    if (d > 1.05) discard;
    float core = smoothstep(0.55, 0.0, d);
    float halo = exp(-d * 2.6);
    float3 col = input.color.rgb * halo + float3(2.4, 2.4, 2.4) * core;
    return float4(col, clamp(halo + core, 0.0, 1.0));
}
