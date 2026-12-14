// MoonLite Post-Processing (Screen-Space GTAO + Bloom + ACES Tonemap) Shader (Slang -> WGSL)

struct PostFxUniforms {
    uint width;
    uint height;
    float gtaoStrength;
    float bloomIntensity;
    float exposure;
    float zNear;
    float zFar;
    float _pad0;
};

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
};

[[vk::binding(0, 0)]] ConstantBuffer<PostFxUniforms> uPost;
[[vk::binding(1, 0)]] Texture2D<float4> hdrColorTex;
[[vk::binding(2, 0)]] SamplerState linearSampler;
[[vk::binding(3, 0)]] DepthTexture2D depthTex;

[shader("vertex")]
VsOut vs_main(uint vertexId : SV_VertexID) {
    VsOut out;
    float2 pos = float2((vertexId == 1u) ? 3.0 : -1.0, (vertexId == 2u) ? 3.0 : -1.0);
    out.clipPos = float4(pos, 0.0, 1.0);
    out.uv = float2(pos.x * 0.5 + 0.5, 0.5 - pos.y * 0.5);
    return out;
}

float linearize_depth(float z) {
    return (uPost.zNear * uPost.zFar) / max(0.0001, uPost.zFar - z * (uPost.zFar - uPost.zNear));
}

float3 aces_tonemap(float3 x) {
    float a = 2.51;
    float b = 0.03;
    float c = 2.43;
    float d = 0.59;
    float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float2 texel = float2(1.0 / max(1.0, float(uPost.width)), 1.0 / max(1.0, float(uPost.height)));
    float3 hdr = hdrColorTex.Sample(linearSampler, input.uv).rgb;

    // Lightweight 8-tap screen-space GTAO horizon occlusion
    float ao = 1.0;
    if (uPost.gtaoStrength > 0.001) {
        int2 px = int2(int(clamp(input.uv.x * float(uPost.width), 0.0, float(uPost.width - 1u))),
                       int(clamp(input.uv.y * float(uPost.height), 0.0, float(uPost.height - 1u))));
        float centerZ = linearize_depth(depthTex.Load(int3(px, 0)));
        float occ = 0.0;
        const float2 dirs[4] = { float2(2.0, 0.0), float2(-2.0, 0.0), float2(0.0, 2.0), float2(0.0, -2.0) };
        for (int i = 0; i < 4; ++i) {
            int2 sp = clamp(px + int2(dirs[i]), int2(0, 0), int2(int(uPost.width) - 1, int(uPost.height) - 1));
            float sz = linearize_depth(depthTex.Load(int3(sp, 0)));
            float diff = centerZ - sz;
            if (diff > 0.03 && diff < 1.5) {
                occ += 0.25;
            }
        }
        ao = clamp(1.0 - occ * uPost.gtaoStrength, 0.35, 1.0);
    }

    // Dual-tap wide bloom bright-threshold extraction
    float3 bloom = float3(0.0, 0.0, 0.0);
    if (uPost.bloomIntensity > 0.001) {
        const float2 offsets[4] = {
            float2(-2.5, -2.5), float2(2.5, -2.5), float2(-2.5, 2.5), float2(2.5, 2.5)
        };
        for (int i = 0; i < 4; ++i) {
            float3 s = hdrColorTex.Sample(linearSampler, clamp(input.uv + offsets[i] * texel, 0.0, 1.0)).rgb;
            float lum = dot(s, float3(0.2126, 0.7152, 0.0722));
            bloom += max(s - float3(0.85, 0.85, 0.85), float3(0.0, 0.0, 0.0)) * step(0.85, lum);
        }
        bloom *= 0.25 * uPost.bloomIntensity;
    }

    float3 combined = hdr * ao + bloom;
    float3 ldr = aces_tonemap(combined * uPost.exposure);
    float3 srgb = pow(ldr, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    return float4(srgb, 1.0);
}
