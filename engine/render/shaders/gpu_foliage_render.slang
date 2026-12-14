// MoonLite GPU-Driven Indirect Grass & Meadow Foliage Renderer (Slang -> WGSL)

struct FoliageRenderUniforms {
    float4x4 viewProj;
    float4 cameraPosTime;   // xyz = camPos, w = time
    float4 sunDirInt;       // xyz = sunDir, w = intensity
    float4 sunColor;        // rgb = sunColor, w = windStrength
    float4 windFog;         // xy = windDir, z = fogDensity, w = reserved
    float4 fogColor;        // rgb = horizon fog color, w = 1
};

struct VisibleFoliage {
    float4 posScale;        // xyz = root pos, w = scale
    float4 bendTint;        // xy = player bend XZ, z = yawRad, w = tint
};

[[vk::binding(0, 0)]] ConstantBuffer<FoliageRenderUniforms> uFol;
[[vk::binding(1, 0)]] StructuredBuffer<VisibleFoliage> visibleFoliage;

struct VsIn {
    float3 localPos   : POSITION; // blade local xyz (y in 0..1)
    float3 localNrm   : NORMAL;
    uint   instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float  tipFrac  : TEXCOORD2;
    float  tint     : TEXCOORD3;
};

[shader("vertex")]
VsOut vs_main(VsIn input) {
    VisibleFoliage vf = visibleFoliage[input.instanceId];
    float yaw = vf.bendTint.z;
    float c = cos(yaw);
    float s = sin(yaw);

    float3 lp = input.localPos * vf.posScale.w;
    float3 rotP = float3(lp.x * c - lp.z * s, lp.y, lp.x * s + lp.z * c);
    float3 rotN = float3(input.localNrm.x * c - input.localNrm.z * s, input.localNrm.y,
                         input.localNrm.x * s + input.localNrm.z * c);

    float tip = clamp(input.localPos.y, 0.0, 1.0);
    float tip2 = tip * tip;
    float t = uFol.cameraPosTime.w;
    float windStr = uFol.sunColor.w;
    float2 wDir = normalize(uFol.windFog.xy + float2(0.001, 0.0));

    // Traveling wind gust wave across the meadow + real-time player wake crush
    float wavePhase = dot(vf.posScale.xz, wDir) * 0.14 - t * (1.8 + windStr * 1.1);
    float gust = (sin(wavePhase) * 0.65 + sin(wavePhase * 2.1 + vf.bendTint.z) * 0.35) * 0.45 * windStr;
    float2 dispXZ = (wDir * gust + vf.bendTint.xy) * tip2;
    float crushY = -min(0.45, length(vf.bendTint.xy) * 0.32) * tip2 * vf.posScale.w;

    float3 wp = vf.posScale.xyz + rotP + float3(dispXZ.x, crushY, dispXZ.y);
    VsOut o;
    o.worldPos = wp;
    o.worldNrm = normalize(rotN + float3(dispXZ.x * 0.4, 0.5, dispXZ.y * 0.4));
    o.clipPos = mul(uFol.viewProj, float4(wp, 1.0));
    o.tipFrac = tip;
    o.tint = vf.bendTint.w;
    return o;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 L = normalize(uFol.sunDirInt.xyz);
    float3 V = normalize(uFol.cameraPosTime.xyz - input.worldPos);

    float3 rootCol = float3(0.08, 0.24, 0.08);
    float3 tipCol  = lerp(float3(0.32, 0.68, 0.20), float3(0.56, 0.74, 0.22), input.tint);
    float3 albedo = lerp(rootCol, tipCol, input.tipFrac);

    // Wrapped diffuse + warm backlit subsurface translucency through grass blades
    float ndotl = clamp(dot(N, L) * 0.5 + 0.5, 0.15, 1.0);
    float backlit = pow(clamp(dot(V, -L), 0.0, 1.0), 3.0) * input.tipFrac * 0.75;
    float ao = 0.42 + 0.58 * input.tipFrac;

    float sunElev = clamp(L.y * 2.5 + 0.2, 0.08, 1.0);
    float3 ambient = albedo * float3(0.24, 0.36, 0.46) * sunElev * ao;
    float3 direct = albedo * (ndotl + backlit) * uFol.sunColor.rgb * uFol.sunDirInt.w * ao;
    float3 col = ambient + direct;

    float dist = length(uFol.cameraPosTime.xyz - input.worldPos);
    float fog = clamp(1.0 - exp(-dist * uFol.windFog.z), 0.0, 0.90);
    col = lerp(col, uFol.fogColor.rgb, fog);
    return float4(col, 1.0);
}
