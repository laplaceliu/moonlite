// MoonLite Post-Processing (Screen-Space GTAO + Bloom + ACES Tonemap) Shader (Slang -> WGSL)

struct PostFxUniforms {
    uint width;
    uint height;
    float gtaoStrength;
    float bloomIntensity;
    float exposure;
    float zNear;
    float zFar;
    float ssrStrength;
    float chromaticAberration;
    float shockwaveStrength;
    float shockwaveRadius;
    uint debugView; // 0=Final, 1=Albedo, 2=Normal, 3=Roughness, 4=LightingOnly, 5=Wireframe
    float4 shockwaveCenterTime; // xy = screen UV center, z = time, w = pad
    float4 aaParams; // x = taaBlend, y = fxaaEnabled, z = taaEnabled, w = pad
};

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
};

[[vk::binding(0, 0)]] ConstantBuffer<PostFxUniforms> uPost;
[[vk::binding(1, 0)]] Texture2D<float4> hdrColorTex;
[[vk::binding(2, 0)]] SamplerState linearSampler;
[[vk::binding(3, 0)]] DepthTexture2D depthTex;
[[vk::binding(4, 0)]] Texture2D<float4> taaHistoryTex;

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

float3 tonemap_uv_to_srgb(float2 uv) {
    float3 h = hdrColorTex.SampleLevel(linearSampler, clamp(uv, 0.0, 1.0), 0.0).rgb;
    float3 ldr = aces_tonemap(h * uPost.exposure);
    return pow(ldr, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float2 uv = input.uv;
    float2 texel = float2(1.0 / max(1.0, float(uPost.width)), 1.0 / max(1.0, float(uPost.height)));

    // Debug visualizer modes (Albedo / Normal / Roughness / Wireframe) bypass distortion & tonemap
    if (uPost.debugView == 1u || uPost.debugView == 2u || uPost.debugView == 3u || uPost.debugView == 5u) {
        float3 rawCol = hdrColorTex.SampleLevel(linearSampler, uv, 0.0).rgb;
        return float4(clamp(rawCol, 0.0, 1.0), 1.0);
    }

    // 1. Shockwave radial ring screen distortion (Right-click shockwave & Boss core explosion)
    if (uPost.shockwaveStrength > 0.001 && uPost.shockwaveRadius > 0.001) {
        float2 d = uv - uPost.shockwaveCenterTime.xy;
        float dist = length(d);
        float ring = exp(-pow((dist - uPost.shockwaveRadius) / 0.06, 2.0));
        float2 dir = (dist > 0.001) ? (d / dist) : float2(0.0, 0.0);
        uv = clamp(uv + dir * ring * uPost.shockwaveStrength * 0.045, 0.001, 0.999);
    }

    // 2. Chromatic Aberration (on player hit / boss phase shock)
    float3 hdr;
    if (uPost.chromaticAberration > 0.001) {
        float2 offset = (uv - float2(0.5, 0.5)) * uPost.chromaticAberration * 0.03;
        hdr.r = hdrColorTex.SampleLevel(linearSampler, clamp(uv + offset, 0.0, 1.0), 0.0).r;
        hdr.g = hdrColorTex.SampleLevel(linearSampler, uv, 0.0).g;
        hdr.b = hdrColorTex.SampleLevel(linearSampler, clamp(uv - offset, 0.0, 1.0), 0.0).b;
    } else {
        hdr = hdrColorTex.SampleLevel(linearSampler, uv, 0.0).rgb;
    }

    // Temporal anti-aliasing history blend (previous frame HDR color)
    if (uPost.aaParams.x > 0.001 && uPost.aaParams.z > 0.5) {
        float3 history = taaHistoryTex.SampleLevel(linearSampler, uv, 0.0).rgb;
        hdr = lerp(hdr, history, clamp(uPost.aaParams.x, 0.0, 0.95));
    }

    int2 px = int2(int(clamp(uv.x * float(uPost.width), 0.0, float(uPost.width - 1u))),
                   int(clamp(uv.y * float(uPost.height), 0.0, float(uPost.height - 1u))));
    float centerDepth = depthTex.Load(int3(px, 0));
    float centerZ = linearize_depth(centerDepth);

    // 3. Lightweight screen-space GTAO
    float ao = 1.0;
    if (uPost.gtaoStrength > 0.001) {
        float occ = 0.0;
        const float2 dirs[4] = { float2(2.0, 0.0), float2(-2.0, 0.0), float2(0.0, 2.0), float2(0.0, -2.0) };
        for (int i = 0; i < 4; ++i) {
            int2 sp = clamp(px + int2(dirs[i]), int2(0, 0), int2(int(uPost.width) - 1, int(uPost.height) - 1));
            float sz = linearize_depth(depthTex.Load(int3(sp, 0)));
            float diff = centerZ - sz;
            if (diff > 0.03 && diff < 1.5) occ += 0.25;
        }
        ao = clamp(1.0 - occ * uPost.gtaoStrength, 0.35, 1.0);
    }

    // 4. Screen-Space Reflections (SSR) for glossy metallic / flooded data-center floors
    float3 ssr = float3(0.0, 0.0, 0.0);
    if (uPost.ssrStrength > 0.001 && centerDepth < 0.999) {
        float3 reflAccum = float3(0.0, 0.0, 0.0);
        float wSum = 0.001;
        // Raymarch upward in screen space to catch glowing neon bullets, explosions, and cores
        for (int stepIdx = 1; stepIdx <= 6; ++stepIdx) {
            float t = float(stepIdx) / 6.0;
            float2 ruv = uv - float2(0.0, t * 0.14);
            if (ruv.y < 0.01) break;
            float3 s = hdrColorTex.SampleLevel(linearSampler, ruv, 0.0).rgb;
            float lum = dot(s, float3(0.2126, 0.7152, 0.0722));
            float bright = smoothstep(0.65, 2.2, lum);
            float w = (1.0 - t * 0.65) * bright;
            reflAccum += s * w;
            wSum += w;
        }
        ssr = (reflAccum / max(1.0, wSum)) * uPost.ssrStrength * 0.55;
    }

    // 5. Dual-ring HDR Neon Bloom
    float3 bloom = float3(0.0, 0.0, 0.0);
    if (uPost.bloomIntensity > 0.001) {
        const float2 offsets[8] = {
            float2(-2.0, -2.0), float2(2.0, -2.0), float2(-2.0, 2.0), float2(2.0, 2.0),
            float2(-5.0,  0.0), float2(5.0,  0.0), float2( 0.0, -5.0), float2(0.0, 5.0)
        };
        for (int i = 0; i < 8; ++i) {
            float3 s = hdrColorTex.SampleLevel(linearSampler, clamp(uv + offsets[i] * texel, 0.0, 1.0), 0.0).rgb;
            float lum = dot(s, float3(0.2126, 0.7152, 0.0722));
            bloom += max(s - float3(0.75, 0.75, 0.75), float3(0.0, 0.0, 0.0)) * step(0.75, lum);
        }
        bloom *= (1.0 / 8.0) * uPost.bloomIntensity;
    }

    float3 combined = hdr * ao + ssr + bloom;
    float3 ldr = aces_tonemap(combined * uPost.exposure);
    float3 srgb = pow(ldr, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));

    // 6. FXAA-style edge-directed anti-aliasing (5-tap luma neighborhood)
    if (uPost.aaParams.y > 0.5) {
        float3 rgbNW = tonemap_uv_to_srgb(uv + float2(-1.0, -1.0) * texel);
        float3 rgbNE = tonemap_uv_to_srgb(uv + float2( 1.0, -1.0) * texel);
        float3 rgbSW = tonemap_uv_to_srgb(uv + float2(-1.0,  1.0) * texel);
        float3 rgbSE = tonemap_uv_to_srgb(uv + float2( 1.0,  1.0) * texel);
        float3 lumW = float3(0.299, 0.587, 0.114);
        float lumaM  = dot(srgb, lumW);
        float lumaNW = dot(rgbNW, lumW);
        float lumaNE = dot(rgbNE, lumW);
        float lumaSW = dot(rgbSW, lumW);
        float lumaSE = dot(rgbSE, lumW);
        float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
        float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
        float2 dir = float2(-((lumaNW + lumaNE) - (lumaSW + lumaSE)),
                             ((lumaNW + lumaSW) - (lumaNE + lumaSE)));
        float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.25 * 0.125, 1.0 / 128.0);
        float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
        dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * texel;
        float3 rgbA = 0.5 * (tonemap_uv_to_srgb(uv + dir * (1.0 / 3.0 - 0.5)) +
                             tonemap_uv_to_srgb(uv + dir * (2.0 / 3.0 - 0.5)));
        float3 rgbB = rgbA * 0.5 + 0.25 * (tonemap_uv_to_srgb(uv - dir * 0.5) +
                                           tonemap_uv_to_srgb(uv + dir * 0.5));
        float lumaB = dot(rgbB, lumW);
        srgb = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    }
    return float4(srgb, 1.0);
}
