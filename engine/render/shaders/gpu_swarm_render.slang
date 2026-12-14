// MoonLite GPU Instanced Mechanical Swarm Renderer (1 Draw Call for 2000+ Agents)

struct SwarmRenderUniforms {
    float4x4 viewProj;
    float4 camPosTime; // xyz = camPos, w = time
    float4 lightDir;   // xyz = dir, w = debugView
};

struct SwarmAgent {
    float4 posHp;
    float4 velScale;
    float4 colorState;
};

struct VsIn {
    float3 position   : POSITION;
    float3 normal     : NORMAL;
    float2 uv         : TEXCOORD0;
    uint   instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float4 coreCol  : TEXCOORD2;
};

[[vk::binding(0, 0)]] ConstantBuffer<SwarmRenderUniforms> uSwarmRen;
[[vk::binding(1, 0)]] StructuredBuffer<SwarmAgent> agents;

[shader("vertex")]
VsOut vs_main(VsIn input) {
    VsOut out;
    SwarmAgent a = agents[input.instanceId];
    if (a.posHp.w <= 0.0) {
        out.clipPos = float4(2.0, 2.0, 2.0, 1.0);
        out.worldPos = float3(0.0, 0.0, 0.0);
        out.worldNrm = float3(0.0, 1.0, 0.0);
        out.coreCol = float4(0.0, 0.0, 0.0, 0.0);
        return out;
    }

    float sc = a.velScale.w;
    float2 dir2 = a.velScale.xz;
    float len2 = length(dir2);
    float2 fwd = (len2 > 0.05) ? (dir2 / len2) : float2(0.0, 1.0);
    float2 rgt = float2(fwd.y, -fwd.x);

    float3 lp = input.position * float3(sc * 0.75, sc * 0.55, sc * 1.25);
    float3 wp = a.posHp.xyz + float3(rgt.x * lp.x + fwd.x * lp.z, lp.y, rgt.y * lp.x + fwd.y * lp.z);
    float3 wn = normalize(float3(rgt.x * input.normal.x + fwd.x * input.normal.z,
                                 input.normal.y,
                                 rgt.y * input.normal.x + fwd.y * input.normal.z));

    out.worldPos = wp;
    out.worldNrm = wn;
    out.clipPos = mul(uSwarmRen.viewProj, float4(wp, 1.0));
    out.coreCol = a.colorState;
    return out;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 V = normalize(uSwarmRen.camPosTime.xyz - input.worldPos);
    float3 L = normalize(uSwarmRen.lightDir.xyz);
    float ndotl = max(dot(N, L), 0.15);
    float rim = pow(1.0 - max(dot(N, V), 0.0), 2.5);

    uint dbg = uint(uSwarmRen.lightDir.w + 0.5);
    if (dbg == 2u) return float4(N * 0.5 + 0.5, 1.0);
    if (dbg == 3u) return float4(0.25, 0.25, 0.25, 1.0);

    float3 hull = float3(0.10, 0.12, 0.16) * ndotl + float3(0.25, 0.30, 0.40) * rim;
    float3 emissive = input.coreCol.rgb * (1.2 + rim * 2.4 + input.coreCol.a * 3.0);
    if (dbg == 1u) return float4(float3(0.18, 0.20, 0.24) + input.coreCol.rgb * 0.4, 1.0);
    return float4(hull + emissive, 1.0);
}
