// MoonLite GPU Verlet Cloth Cape Renderer (Slang -> WGSL)

struct ClothRenderUniforms {
    float4x4 viewProj;
    float4 sunDirInt;    // xyz = sunDir, w = intensity
    float4 sunColor;     // rgb = sunColor, w = cols
    float4 baseColor;    // rgb = scarf primary color, w = rows
    float4 trimColor;    // rgb = scarf gold trim/emissive color, w = time
};

struct ClothNode {
    float4 posInvMass;
    float4 prevPosPad;   // w = rowFrac (0..1)
};

[[vk::binding(0, 0)]] ConstantBuffer<ClothRenderUniforms> uClothR;
[[vk::binding(1, 0)]] StructuredBuffer<ClothNode> nodes;

struct VsOut {
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float2 uv       : TEXCOORD2;
};

[shader("vertex")]
VsOut vs_main(uint vid : SV_VertexID) {
    uint cols = max(2u, uint(uClothR.sunColor.w));
    uint rows = max(2u, uint(uClothR.baseColor.w));
    uint quadIdx = vid / 6u;
    uint corner = vid % 6u;

    uint qx = quadIdx % (cols - 1u);
    uint qy = min(quadIdx / (cols - 1u), rows - 2u);

    uint2 offsets[6] = {
        uint2(0u, 0u), uint2(1u, 0u), uint2(1u, 1u),
        uint2(0u, 0u), uint2(1u, 1u), uint2(0u, 1u)
    };
    uint2 co = offsets[corner];
    uint cx = qx + co.x;
    uint cy = qy + co.y;
    uint idx = cy * cols + cx;

    float3 p = nodes[idx].posInvMass.xyz;
    uint cxR = min(cx + 1u, cols - 1u);
    uint cyD = min(cy + 1u, rows - 1u);
    float3 pR = nodes[cy * cols + cxR].posInvMass.xyz;
    float3 pD = nodes[cyD * cols + cx].posInvMass.xyz;
    float3 nrm = normalize(cross(pD - p, pR - p) + float3(0.0, 0.001, 0.0));

    VsOut o;
    o.worldPos = p;
    o.worldNrm = nrm;
    o.uv = float2(float(cx) / float(cols - 1u), float(cy) / float(rows - 1u));
    o.clipPos = mul(uClothR.viewProj, float4(p, 1.0));
    return o;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float3 N = normalize(input.worldNrm);
    float3 L = normalize(uClothR.sunDirInt.xyz);
    // Two-sided silk cloth shading with golden embroidered hem & wind runes
    float ndotl = abs(dot(N, L)) * 0.75 + 0.25;
    float hem = smoothstep(0.84, 0.94, input.uv.y) + smoothstep(0.06, 0.0, input.uv.x) + smoothstep(0.94, 1.0, input.uv.x);
    float3 albedo = lerp(uClothR.baseColor.rgb, uClothR.trimColor.rgb, clamp(hem, 0.0, 1.0));
    float3 emissive = uClothR.trimColor.rgb * smoothstep(0.88, 0.98, input.uv.y) * 0.55;
    float3 lit = albedo * (0.28 + ndotl * uClothR.sunColor.rgb * uClothR.sunDirInt.w * 0.85) + emissive;
    return float4(lit, 1.0);
}
