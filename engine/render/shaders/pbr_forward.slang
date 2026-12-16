// MoonLite Clustered Forward+ GPU-Driven PBR + CSM Shadows + Prefiltered IBL Shader (Slang -> WGSL)

struct FrameGlobals {
    float4x4 viewProj;
    float4x4 viewMat;
    float4x4 shadowViewProj[4];
    float4x4 spotViewProj[8];
    float4 cascadeSplits;  // 4 cascade far distances in view space
    float4 cameraPosTime;  // xyz = camera world pos, w = time
    float4 lightDirInt;    // xyz = directional light dir (toward light), w = intensity
    float4 lightColor;     // rgb = directional light color, w = ibl strength
    uint4 screenCluster;   // x = width, y = height, z = debugView (0..5), w = cascadeCount (0 disables shadows)
    float4 clipNearFar;    // x = zNear, y = zFar, z = useClusterLights, w = shadowBias
};

struct MaterialParams {
    float4 baseColorFactor; // rgb = tint, a = alpha
    float4 pbrParams;       // x = roughness, y = metallic, z = ao, w = hasAlbedoTex
    float4 texFlags;        // x = hasAlbedoTex, y = hasNormalTex, z = hasMetallicRoughnessTex, w = hasAOTex
    float4 normalScalePad;  // x = normalScale
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere; // w = radius
    float4 colorRoughness; // rgb = albedo, a = roughness (<=0 uses uMat)
    float4 emissiveMetal;  // rgb = HDR emissive, a = metallic (<0 uses uMat)
    float4 extraParams;    // x = alpha, y = boneIndex (0 => unskinned)
};

struct PointLightData {
    float4 posRadius;     // xyz = view-space position, w = radius
    float4 colorInt;      // rgb = color, w = intensity
    float4 directionCone; // xyz = view-space spot direction, w = outer cone cosine
    float4 coneParams;    // x = inner cone cosine, y = castShadow, z = shadow slot
};

struct ClusterLightList {
    uint count;
    uint indices[63];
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
    float3 viewPos        : TEXCOORD2;
    float2 uv             : TEXCOORD3;
    float4 colorRoughness : TEXCOORD4;
    float4 emissiveMetal  : TEXCOORD5;
    float  alpha          : TEXCOORD6;
};

// Aligned to WebGPU maxBindGroups = 4:
// Group 0: FrameGlobals + CSM Shadow Atlas + IBL EnvMap + BRDF LUT
[[vk::binding(0, 0)]] ConstantBuffer<FrameGlobals> uFrame;
[[vk::binding(1, 0)]] DepthTexture2D shadowAtlas;
[[vk::binding(2, 0)]] SamplerComparisonState shadowSampler;
[[vk::binding(3, 0)]] Texture2D<float4> iblEnvMap;
[[vk::binding(4, 0)]] SamplerState envSampler;
[[vk::binding(5, 0)]] Texture2D<float4> brdfLut;
[[vk::binding(6, 0)]] DepthTexture2D spotShadowAtlas;

// Group 1: Material UBO + KTX2 PBR texture slots + Sampler
[[vk::binding(0, 1)]] ConstantBuffer<MaterialParams> uMat;
[[vk::binding(1, 1)]] Texture2D<float4> albedoTex;
[[vk::binding(2, 1)]] SamplerState matSampler;
[[vk::binding(3, 1)]] Texture2D<float4> normalTex;
[[vk::binding(4, 1)]] Texture2D<float4> metallicRoughnessTex;
[[vk::binding(5, 1)]] Texture2D<float4> aoTex;

// Group 2: Scene Storage Buffers (Transforms/Instances, VisibleIndices, PointLights, ClusterGrid, BonePalette)
[[vk::binding(0, 2)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(1, 2)]] StructuredBuffer<uint> visibleIndices;
[[vk::binding(2, 2)]] StructuredBuffer<PointLightData> lights;
[[vk::binding(3, 2)]] StructuredBuffer<ClusterLightList> clusterGrid;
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
    out.viewPos = mul(uFrame.viewMat, wp).xyz;
    out.clipPos = mul(uFrame.viewProj, wp);
    out.uv = input.uv;
    out.colorRoughness = inst.colorRoughness;
    out.emissiveMetal = inst.emissiveMetal;
    out.alpha = clamp(inst.extraParams.x, 0.0, 1.0);
    return out;
}

static const float PI = 3.14159265359;

float distribution_ggx(float ndoth, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float denom = (ndoth * ndoth * (a2 - 1.0) + 1.0);
    return a2 / max(PI * denom * denom, 0.0001);
}

float geometry_schlick_ggx(float ndotv, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return ndotv / max(ndotv * (1.0 - k) + k, 0.0001);
}

float geometry_smith(float ndotv, float ndotl, float roughness) {
    return geometry_schlick_ggx(ndotv, roughness) * geometry_schlick_ggx(ndotl, roughness);
}

float3 fresnel_schlick(float cosTheta, float3 f0) {
    return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float3 eval_pbr_light(float3 N, float3 V, float3 L, float3 lightRadiance,
                      float3 albedo, float roughness, float metallic, float3 f0) {
    float3 H = normalize(V + L);
    float ndotl = max(dot(N, L), 0.0);
    if (ndotl <= 0.0) return float3(0.0, 0.0, 0.0);
    float ndotv = max(dot(N, V), 0.001);
    float ndoth = max(dot(N, H), 0.0);
    float vdoth = max(dot(V, H), 0.0);

    float D = distribution_ggx(ndoth, roughness);
    float G = geometry_smith(ndotv, ndotl, roughness);
    float3 F = fresnel_schlick(vdoth, f0);
    float3 specular = (D * G * F) / max(4.0 * ndotv * ndotl, 0.001);
    float3 kD = (float3(1.0, 1.0, 1.0) - F) * (1.0 - metallic);
    return (kD * albedo / PI + specular) * lightRadiance * ndotl;
}

float2 dir_to_equirect_uv(float3 d) {
    float phi = atan2(d.z, d.x);
    float theta = asin(clamp(d.y, -1.0, 1.0));
    return float2(phi / (2.0 * PI) + 0.5, 0.5 - theta / PI);
}

// Tangent-space normal mapping using screen-space derivatives (no vertex tangent required).
float3 perturb_normal_derivative(float3 N, float3 worldPos, float2 uv, float3 normalSample, float normalScale) {
    float3 dp1 = ddx(worldPos);
    float3 dp2 = ddy(worldPos);
    float2 duv1 = ddx(uv);
    float2 duv2 = ddy(uv);
    float3 dp2perp = cross(dp2, N);
    float3 dp1perp = cross(N, dp1);
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = rsqrt(max(dot(T, T), dot(B, B)) + 1e-6);
    T *= invmax;
    B *= invmax;
    float3 n = normalSample * 2.0 - 1.0;
    n.xy *= normalScale;
    n.z = max(n.z, 0.05);
    return normalize(T * n.x + B * n.y + N * n.z);
}

float sample_csm_shadow_pcf(float3 worldPos, float viewZ) {
    uint cascades = uFrame.screenCluster.w;
    if (cascades == 0u) return 1.0;

    uint cIdx = 0u;
    if (viewZ > uFrame.cascadeSplits.x && cascades > 1u) cIdx = 1u;
    if (viewZ > uFrame.cascadeSplits.y && cascades > 2u) cIdx = 2u;
    if (viewZ > uFrame.cascadeSplits.z && cascades > 3u) cIdx = 3u;

    float4 sc = mul(uFrame.shadowViewProj[cIdx], float4(worldPos, 1.0));
    float3 ndc = sc.xyz / max(0.0001, sc.w);
    float2 baseUv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (baseUv.x < 0.01 || baseUv.x > 0.99 || baseUv.y < 0.01 || baseUv.y > 0.99 || ndc.z < 0.0 || ndc.z > 1.0) {
        return 1.0;
    }

    // 2x2 cascade tile atlas mapping
    float2 tileOff = float2(float(cIdx & 1u) * 0.5, float(cIdx >> 1u) * 0.5);
    float2 atlasUv = tileOff + baseUv * 0.5;
    float bias = uFrame.clipNearFar.w;
    float cmpZ = ndc.z - bias;
    float texel = 1.0 / 1024.0;

    // 3x3 PCF
    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            float2 suv = clamp(atlasUv + float2(float(dx), float(dy)) * texel, tileOff, tileOff + float2(0.499, 0.499));
            sum += shadowAtlas.SampleCmpLevelZero(shadowSampler, suv, cmpZ);
        }
    }
    return sum / 9.0;
}

float sample_spot_shadow(float3 worldPos, uint slot) {
    if (slot >= 8u) return 1.0;
    float4 sc = mul(uFrame.spotViewProj[slot], float4(worldPos, 1.0));
    if (sc.w <= 0.0001) return 1.0;
    float3 ndc = sc.xyz / sc.w;
    float2 baseUv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (baseUv.x < 0.01 || baseUv.x > 0.99 || baseUv.y < 0.01 || baseUv.y > 0.99 || ndc.z < 0.0 || ndc.z > 1.0) {
        return 1.0;
    }
    float2 tileOff = float2(float(slot & 3u), float(slot >> 2u)) * 0.25;
    float2 uv = tileOff + baseUv * 0.25;
    float bias = uFrame.clipNearFar.w;
    float texel = 1.0 / 1024.0;
    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            float2 suv = clamp(uv + float2(float(dx), float(dy)) * texel, tileOff, tileOff + float2(0.249, 0.249));
            sum += spotShadowAtlas.SampleCmpLevelZero(shadowSampler, suv, ndc.z - bias);
        }
    }
    return sum / 9.0;
}

[shader("fragment")]
float4 fs_main(VertexOutput input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 V = normalize(uFrame.cameraPosTime.xyz - input.worldPos);
    float3 L = normalize(uFrame.lightDirInt.xyz);
    uint dbg = uFrame.screenCluster.z;

    float3 baseTint = (input.colorRoughness.a > 0.0) ? input.colorRoughness.rgb : uMat.baseColorFactor.rgb;
    float3 albedo = baseTint;
    if (uMat.texFlags.x > 0.5) {
        albedo *= albedoTex.Sample(matSampler, input.uv).rgb;
    }
    float roughness = clamp((input.colorRoughness.a > 0.0) ? input.colorRoughness.a : uMat.pbrParams.x, 0.04, 1.0);
    float metallic = clamp((input.emissiveMetal.a >= 0.0) ? input.emissiveMetal.a : uMat.pbrParams.y, 0.0, 1.0);
    float3 emissive = input.emissiveMetal.rgb;
    float ao = uMat.pbrParams.z;
    if (uMat.texFlags.z > 0.5) {
        float4 mr = metallicRoughnessTex.Sample(matSampler, input.uv);
        roughness = clamp(roughness * mr.g, 0.04, 1.0);
        metallic = clamp(metallic * mr.b, 0.0, 1.0);
    }
    if (uMat.texFlags.w > 0.5) {
        ao *= aoTex.Sample(matSampler, input.uv).r;
    }
    if (uMat.texFlags.y > 0.5) {
        float3 normalSample = normalTex.Sample(matSampler, input.uv).xyz;
        N = perturb_normal_derivative(N, input.worldPos, input.uv, normalSample, uMat.normalScalePad.x);
    }

    // Subtle sci-fi floor panel grid & metallic wear variation on horizontal floor tiles
    if (N.y > 0.85 && abs(input.worldPos.y) < 0.25) {
        float2 g = abs(frac(input.worldPos.xz * 0.5) - 0.5);
        float seam = smoothstep(0.46, 0.495, max(g.x, g.y));
        float wear = 0.06 * sin(input.worldPos.x * 1.7) * cos(input.worldPos.z * 1.3);
        albedo = lerp(albedo, albedo * 0.45, seam * 0.7);
        roughness = clamp(roughness + wear + seam * 0.22, 0.05, 0.95);
    }

    // Render Pass Visualizer modes
    if (dbg == 1u) return float4(albedo + emissive * 0.3, 1.0);                  // Albedo
    if (dbg == 2u) return float4(N * 0.5 + 0.5, 1.0);                            // Normal
    if (dbg == 3u) return float4(roughness, roughness, roughness, 1.0);          // Roughness
    if (dbg == 5u) {                                                              // Wireframe
        float2 f = abs(frac(input.uv) - 0.5);
        float2 df = max(fwidth(input.uv), float2(0.002, 0.002));
        float edge = max(smoothstep(0.47 - df.x, 0.495, f.x), smoothstep(0.47 - df.y, 0.495, f.y));
        float3 wireCol = lerp(float3(0.04, 0.07, 0.12), float3(0.15, 0.95, 1.0) + emissive * 0.4, edge);
        return float4(wireCol, 1.0);
    }

    float3 evalAlbedo = (dbg == 4u) ? float3(0.75, 0.75, 0.75) : albedo;         // Lighting Only
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), evalAlbedo, metallic);

    float viewZ = max(0.01, -input.viewPos.z);
    float shadow = sample_csm_shadow_pcf(input.worldPos, viewZ);

    float3 direct = eval_pbr_light(
        N, V, L, uFrame.lightColor.rgb * uFrame.lightDirInt.w,
        evalAlbedo, roughness, metallic, f0) * shadow;

    // Clustered point lights evaluation
    if (uFrame.clipNearFar.z > 0.5) {
        uint cx = min(15u, uint((input.clipPos.x / max(1.0, float(uFrame.screenCluster.x))) * 16.0));
        uint cy = min(8u, uint((input.clipPos.y / max(1.0, float(uFrame.screenCluster.y))) * 9.0));
        float zNear = max(0.01, uFrame.clipNearFar.x);
        float zFar = max(zNear + 1.0, uFrame.clipNearFar.y);
        uint cz = min(23u, uint(floor(log(max(zNear, viewZ) / zNear) / log(zFar / zNear) * 24.0)));
        uint clusterIdx = cx + cy * 16u + cz * 16u * 9u;
        uint lcount = min(clusterGrid[clusterIdx].count, 63u);
        for (uint i = 0u; i < lcount; ++i) {
            uint li = clusterGrid[clusterIdx].indices[i];
            PointLightData pl = lights[li];
            float3 toL = pl.posRadius.xyz - input.viewPos;
            float dist = length(toL);
            if (dist >= pl.posRadius.w || dist <= 0.001) continue;
            float3 Ldir = toL / dist;
            float atten = pow(clamp(1.0 - dist / pl.posRadius.w, 0.0, 1.0), 2.0);
            float spotAtten = 1.0;
            if (pl.directionCone.w > 0.0) {
                float cosAngle = dot(normalize(pl.directionCone.xyz), -Ldir);
                float outer = pl.directionCone.w;
                float inner = max(pl.coneParams.x, outer + 0.0001);
                if (cosAngle < outer) continue;
                spotAtten = smoothstep(outer, inner, cosAngle);
            }
            float3 contrib = eval_pbr_light(N, V, Ldir, pl.colorInt.rgb * pl.colorInt.w * atten * spotAtten,
                                            evalAlbedo, roughness, metallic, f0);
            if (pl.coneParams.y > 0.5) {
                contrib *= sample_spot_shadow(input.worldPos, uint(max(0.0, pl.coneParams.z)));
            }
            direct += contrib;
        }
    }

    // Prefiltered IBL + BRDF LUT (skipped on software rasterizers where iblStrength == 0)
    float3 ibl = float3(0.0, 0.0, 0.0);
    if (uFrame.lightColor.w > 0.001) {
        float ndotv = max(dot(N, V), 0.001);
        float3 R = reflect(-V, N);
        float3 diffEnv = iblEnvMap.Sample(envSampler, dir_to_equirect_uv(N)).rgb;
        float3 specEnv = iblEnvMap.Sample(envSampler, dir_to_equirect_uv(R)).rgb * (1.0 - roughness * 0.65);
        float2 brdf = brdfLut.Sample(envSampler, float2(ndotv, roughness)).rg;
        float3 kS_ibl = fresnel_schlick(ndotv, f0);
        float3 kD_ibl = (1.0 - kS_ibl) * (1.0 - metallic);
        ibl = (kD_ibl * evalAlbedo * diffEnv + specEnv * (f0 * brdf.x + brdf.y)) * uFrame.lightColor.w * ao;
    }

    // Preserve boneMatrices reference so WGSL layout matches BindGroupLayout
    float skinRef = boneMatrices[0][0][0] * 0.0;
    float3 finalEmissive = (dbg == 4u) ? float3(0.0, 0.0, 0.0) : emissive;
    return float4(direct + ibl + finalEmissive + float3(skinRef, skinRef, skinRef), input.alpha);
}
