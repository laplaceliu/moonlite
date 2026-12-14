// MoonLite Clustered Forward+ GPU-Driven PBR + IBL + ACES Shader (Slang -> WGSL)

struct FrameGlobals {
    float4x4 viewProj;
    float4x4 viewMat;
    float4 cameraPosTime;  // xyz = camera world pos, w = time
    float4 lightDirInt;    // xyz = directional light dir (toward light), w = intensity
    float4 lightColor;     // rgb = directional light color, w = ambient/IBL strength
    float4 baseColorRough; // rgb = albedo, w = roughness
    float4 metallicSpec;   // x = metallic, y = ao, z = exposure, w = zNear
    uint4 screenCluster;   // x = width, y = height, z = zFar*100, w = useClusterLights
};

struct InstanceInput {
    float4x4 worldMatrix;
    float4 boundingSphere;
};

struct PointLightData {
    float4 posRadius; // xyz = view-space position, w = radius
    float4 colorInt;  // rgb = color, w = intensity
};

struct ClusterLightList {
    uint count;
    uint indices[63];
};

struct VertexInput {
    float3 position : POSITION;
    float3 normal   : NORMAL;
    uint instanceId : SV_InstanceID;
};

struct VertexOutput {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float3 viewPos  : TEXCOORD2;
};

[[vk::binding(0, 0)]] ConstantBuffer<FrameGlobals> uFrame;
[[vk::binding(0, 1)]] StructuredBuffer<InstanceInput> instances;
[[vk::binding(1, 1)]] StructuredBuffer<uint> visibleIndices;
[[vk::binding(0, 2)]] StructuredBuffer<PointLightData> lights;
[[vk::binding(1, 2)]] StructuredBuffer<ClusterLightList> clusterGrid;

[shader("vertex")]
VertexOutput vs_main(VertexInput input) {
    VertexOutput out;
    uint realIdx = visibleIndices[input.instanceId];
    float4x4 model = instances[realIdx].worldMatrix;
    float4 wp = mul(model, float4(input.position, 1.0));
    float3 wn = mul((float3x3)model, input.normal);
    out.worldPos = wp.xyz;
    out.worldNrm = normalize(wn);
    out.viewPos = mul(uFrame.viewMat, wp).xyz;
    out.clipPos = mul(uFrame.viewProj, wp);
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

float3 aces_tonemap(float3 x) {
    float a = 2.51;
    float b = 0.03;
    float c = 2.43;
    float d = 0.59;
    float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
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

[shader("fragment")]
float4 fs_main(VertexOutput input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 V = normalize(uFrame.cameraPosTime.xyz - input.worldPos);
    float3 L = normalize(uFrame.lightDirInt.xyz);

    float3 albedo = uFrame.baseColorRough.rgb;
    float roughness = clamp(uFrame.baseColorRough.w, 0.04, 1.0);
    float metallic = clamp(uFrame.metallicSpec.x, 0.0, 1.0);
    float ao = uFrame.metallicSpec.y;
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    float3 direct = eval_pbr_light(
        N, V, L, uFrame.lightColor.rgb * uFrame.lightDirInt.w,
        albedo, roughness, metallic, f0);

    // Clustered point lights evaluation
    if (uFrame.screenCluster.w > 0u) {
        uint cx = min(15u, uint((input.clipPos.x / max(1.0, float(uFrame.screenCluster.x))) * 16.0));
        uint cy = min(8u, uint((input.clipPos.y / max(1.0, float(uFrame.screenCluster.y))) * 9.0));
        float zNear = max(0.01, uFrame.metallicSpec.w);
        float zFar = max(zNear + 1.0, float(uFrame.screenCluster.z) * 0.01);
        float viewZ = max(zNear, -input.viewPos.z);
        uint cz = min(23u, uint(floor(log(viewZ / zNear) / log(zFar / zNear) * 24.0)));
        uint clusterIdx = cx + cy * 16u + cz * 16u * 9u;
        uint lcount = min(clusterGrid[clusterIdx].count, 63u);
        for (uint i = 0u; i < lcount; ++i) {
            uint li = clusterGrid[clusterIdx].indices[i];
            PointLightData pl = lights[li];
            float3 toL = pl.posRadius.xyz - input.viewPos;
            float dist = length(toL);
            if (dist < pl.posRadius.w && dist > 0.001) {
                float atten = pow(clamp(1.0 - dist / pl.posRadius.w, 0.0, 1.0), 2.0);
                direct += eval_pbr_light(N, V, toL / dist, pl.colorInt.rgb * pl.colorInt.w * atten,
                                         albedo, roughness, metallic, f0);
            }
        }
    }

    // Procedural Hemisphere IBL approximation
    float ndotv = max(dot(N, V), 0.001);
    float3 R = reflect(-V, N);
    float skyFactor = 0.5 * N.y + 0.5;
    float3 skyIrradiance = lerp(float3(0.08, 0.09, 0.12), float3(0.32, 0.45, 0.72), skyFactor);
    float3 envSpec = lerp(float3(0.10, 0.10, 0.14), float3(0.75, 0.85, 1.0), 0.5 * R.y + 0.5) * (1.0 - roughness * 0.7);
    float3 kS_ibl = fresnel_schlick(ndotv, f0);
    float3 kD_ibl = (1.0 - kS_ibl) * (1.0 - metallic);
    float3 ibl = (kD_ibl * albedo * skyIrradiance + kS_ibl * envSpec) * uFrame.lightColor.w * ao;

    float3 hdr = direct + ibl;
    float3 ldr = aces_tonemap(hdr * uFrame.metallicSpec.z);
    float3 srgb = pow(ldr, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    return float4(srgb, 1.0);
}
