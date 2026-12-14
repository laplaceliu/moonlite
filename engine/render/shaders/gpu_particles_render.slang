// MoonLite GPU Particle Velocity-Stretched Spark Renderer (HDR Additive)

struct ParticleRenderUniforms {
    float4x4 viewProj;
    float4 camRight; // xyz = camera right
    float4 camUp;    // xyz = camera up
};

struct ParticleData {
    float4 posLife;
    float4 velMaxLife;
    float4 colorSize;
};

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : TEXCOORD1;
};

[[vk::binding(0, 0)]] ConstantBuffer<ParticleRenderUniforms> uRender;
[[vk::binding(1, 0)]] StructuredBuffer<ParticleData> particles;

[shader("vertex")]
VsOut vs_main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    VsOut out;
    ParticleData p = particles[instanceId];
    if (p.posLife.w <= 0.0) {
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

    float lifeFrac = clamp(p.posLife.w / max(0.001, p.velMaxLife.w), 0.0, 1.0);
    float sz = p.colorSize.a * (0.35 + 0.65 * lifeFrac);

    // Velocity-stretched spark trail axis
    float3 vel = p.velMaxLife.xyz;
    float speed = length(vel);
    float3 stretchDir = (speed > 0.25) ? (vel / speed) : uRender.camUp.xyz;
    float stretchLen = clamp(speed * 0.045, sz, sz * 4.5);

    float3 worldPos = p.posLife.xyz +
                      uRender.camRight.xyz * (c.x * sz) +
                      (uRender.camUp.xyz * sz + stretchDir * stretchLen) * c.y;

    out.clipPos = mul(uRender.viewProj, float4(worldPos, 1.0));
    out.uv = c;
    out.color = float4(p.colorSize.rgb * (1.2 + lifeFrac * 1.6), lifeFrac);
    return out;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float r2 = dot(input.uv, input.uv);
    if (r2 > 1.0) discard;
    float glow = exp(-r2 * 3.5);
    return float4(input.color.rgb * glow, input.color.a * glow);
}
