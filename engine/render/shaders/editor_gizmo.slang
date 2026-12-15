// MoonLite Editor Gizmo / Grid / Selection Outline Overlay (Slang -> WGSL)
// Full-screen overlay pass: anti-aliased infinite ground grid, screen-constant T/R/S
// manipulator, selection bounds wireframe and Sobel-style pick-texture selection outline.

struct EditorGizmoUniforms {
    float4 cameraPos;      // xyz camera world position
    float4 cameraForward;  // xyz forward, w = tanHalfFovY
    float4 cameraRight;    // xyz right, w = aspect
    float4 cameraUp;       // xyz up, w = gridEnabled
    float4 selectedOrigin; // xyz selected origin, w = hasSelection
    float4 selectedScale;  // xyz selected scale, w = outlineEnabled
    float4 gizmoParams;    // x = mode (0 T,1 R,2 S), y = active axis, z = viewportW, w = viewportH
    uint selectedEntityBits;
    uint gridEnabled;
    uint outlineEnabled;
    uint _pad;
};

[[vk::binding(0, 0)]] ConstantBuffer<EditorGizmoUniforms> uGizmo;
[[vk::binding(1, 0)]] Texture2D<uint> pickTex;

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut vs_main(uint vertexId : SV_VertexID) {
    VsOut o;
    float2 pos = float2(vertexId == 1 ? 3.0 : -1.0, vertexId == 2 ? 3.0 : -1.0);
    o.clipPos = float4(pos, 0.0, 1.0);
    o.uv = float2(pos.x * 0.5 + 0.5, 0.5 - pos.y * 0.5);
    return o;
}

float2 toPixel(float3 world, out float depth) {
    float3 rel = world - uGizmo.cameraPos.xyz;
    float z = dot(rel, uGizmo.cameraForward.xyz);
    float tanHalf = max(0.01, uGizmo.cameraForward.w);
    float aspect = max(0.01, uGizmo.cameraRight.w);
    depth = z;
    if (z <= 0.001) {
        return float2(-100000.0, -100000.0);
    }
    float nx = dot(rel, uGizmo.cameraRight.xyz) / (z * tanHalf * aspect);
    float ny = dot(rel, uGizmo.cameraUp.xyz) / (z * tanHalf);
    return float2((nx * 0.5 + 0.5) * uGizmo.gizmoParams.z,
                  (0.5 - ny * 0.5) * uGizmo.gizmoParams.w);
}

float segmentDist(float2 p, float2 a, float2 b) {
    float2 ab = b - a;
    float len2 = dot(ab, ab);
    if (len2 < 1e-4) return length(p - a);
    float t = clamp(dot(p - a, ab) / len2, 0.0, 1.0);
    return length(p - (a + ab * t));
}

float lineMask(float dist, float halfWidth) {
    return 1.0 - smoothstep(halfWidth, halfWidth + 1.25, dist);
}

float4 overlayGrid(float2 pixel) {
    float2 vp = max(uGizmo.gizmoParams.zw, float2(1.0, 1.0));
    float2 ndc = float2((pixel.x / vp.x) * 2.0 - 1.0, 1.0 - (pixel.y / vp.y) * 2.0);
    float tanHalf = max(0.01, uGizmo.cameraForward.w);
    float aspect = max(0.01, uGizmo.cameraRight.w);
    float3 ray = normalize(uGizmo.cameraForward.xyz +
                           uGizmo.cameraRight.xyz * (ndc.x * tanHalf * aspect) +
                           uGizmo.cameraUp.xyz * (ndc.y * tanHalf));
    // Derivative instructions must execute in uniform control flow. Compute the grid
    // footprint unconditionally with a guarded divisor, then mask the result below.
    float rayY = ray.y < 0.0 ? -max(abs(ray.y), 1e-5) : max(abs(ray.y), 1e-5);
    float t = -uGizmo.cameraPos.y / rayY;
    float3 hit = uGizmo.cameraPos.xyz + ray * t;
    float2 coord = hit.xz;
    float2 fw = max(fwidth(coord), float2(1e-5, 1e-5));

    float2 minorCell = abs(frac(coord - 0.5) - 0.5) / fw;
    float minorLine = min(minorCell.x, minorCell.y);
    float aMinor = (1.0 - min(minorLine, 1.0)) * 0.28;

    float2 majorCoord = coord * 0.1;
    float2 majorFw = fw * 0.1;
    float2 majorCell = abs(frac(majorCoord - 0.5) - 0.5) / max(majorFw, float2(1e-5, 1e-5));
    float majorLine = min(majorCell.x, majorCell.y);
    float aMajor = (1.0 - min(majorLine, 1.0)) * 0.55;

    float fade = saturate(exp(-t * 0.012));
    float alpha = max(aMinor, aMajor) * fade;
    float3 color = aMajor > aMinor ? float3(0.42, 0.55, 0.72) : float3(0.28, 0.34, 0.42);
    float valid = (uGizmo.gridEnabled == 0u ? 0.0 : 1.0) *
                  (abs(ray.y) < 1e-5 ? 0.0 : 1.0) *
                  (abs(uGizmo.cameraPos.y) < 1e-4 ? 0.0 : 1.0) *
                  (t <= 0.0 ? 0.0 : 1.0);
    return float4(color, alpha * valid);
}

float4 overlayOutline(float2 pixel) {
    if (uGizmo.outlineEnabled == 0u || uGizmo.selectedEntityBits == 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    int2 vp = int2(max(uGizmo.gizmoParams.zw, float2(1.0, 1.0)));
    int2 p = int2(clamp(pixel, float2(0.0, 0.0), float2(vp.x - 1, vp.y - 1)));
    uint center = pickTex.Load(int3(p, 0));
    if (center != uGizmo.selectedEntityBits) return float4(0.0, 0.0, 0.0, 0.0);
    bool edge = false;
    const int2 offs[4] = { int2(1,0), int2(-1,0), int2(0,1), int2(0,-1) };
    for (int i = 0; i < 4; ++i) {
        int2 q = clamp(p + offs[i], int2(0, 0), vp - int2(1, 1));
        if (pickTex.Load(int3(q, 0)) != center) edge = true;
    }
    if (!edge) return float4(0.0, 0.0, 0.0, 0.0);
    return float4(1.0, 0.72, 0.22, 0.95);
}

void addSegment(float2 pixel, float2 a, float2 b, float halfWidth, float3 color, inout float4 acc) {
    if (a.x < -50000.0 || b.x < -50000.0) return;
    float d = segmentDist(pixel, a, b);
    float m = lineMask(d, halfWidth);
    float alpha = m * 0.95;
    acc.rgb = lerp(acc.rgb, color, alpha);
    acc.a = max(acc.a, alpha);
}

float4 overlayGizmo(float2 pixel) {
    if (uGizmo.selectedOrigin.w < 0.5) return float4(0.0, 0.0, 0.0, 0.0);
    float3 origin = uGizmo.selectedOrigin.xyz;
    float d0 = 0.0;
    float2 o = toPixel(origin, d0);
    if (d0 <= 0.001) return float4(0.0, 0.0, 0.0, 0.0);

    float tanHalf = max(0.01, uGizmo.cameraForward.w);
    float axisLen = max(0.15, d0 * tanHalf * 0.30);
    uint activeAxis = uint(uGizmo.gizmoParams.y + 0.5);
    float mode = uGizmo.gizmoParams.x;

    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    const float3 axes[3] = { float3(1,0,0), float3(0,1,0), float3(0,0,1) };
    const float3 colors[3] = { float3(0.95,0.25,0.25), float3(0.25,0.92,0.35), float3(0.28,0.48,1.0) };
    for (int i = 0; i < 3; ++i) {
        bool active = activeAxis == uint(i + 1);
        float3 c = active ? lerp(colors[i], float3(1.0, 0.92, 0.35), 0.65) : colors[i];
        float3 tip = origin + axes[i] * axisLen;
        float d1 = 0.0;
        float2 tpx = toPixel(tip, d1);
        float2 o2 = toPixel(origin, d0);
        float hw = active ? 3.2 : 2.0;
        addSegment(pixel, o2, tpx, hw, c, acc);
        if (mode < 1.5) {
            // Arrow head / endpoint marker
            float dm = length(pixel - tpx);
            float marker = 1.0 - smoothstep(active ? 6.0 : 4.5, active ? 8.0 : 6.5, dm);
            acc.rgb = lerp(acc.rgb, c, marker);
            acc.a = max(acc.a, marker);
        } else {
            // Rotate/Scale ring marker at tip
            float ring = abs(length(pixel - tpx) - (active ? 7.0 : 5.0));
            float mark = lineMask(ring, active ? 1.8 : 1.2);
            acc.rgb = lerp(acc.rgb, c, mark);
            acc.a = max(acc.a, mark);
        }
    }
    return acc;
}

float4 overlaySelectionBounds(float2 pixel) {
    if (uGizmo.selectedOrigin.w < 0.5) return float4(0.0, 0.0, 0.0, 0.0);
    float3 center = uGizmo.selectedOrigin.xyz;
    float3 half = max(abs(uGizmo.selectedScale.xyz) * 0.5, float3(0.05, 0.05, 0.05));
    float3 mn = center - half;
    float3 mx = center + half;
    float3 corners[8] = {
        float3(mn.x, mn.y, mn.z), float3(mx.x, mn.y, mn.z),
        float3(mn.x, mx.y, mn.z), float3(mx.x, mx.y, mn.z),
        float3(mn.x, mn.y, mx.z), float3(mx.x, mn.y, mx.z),
        float3(mn.x, mx.y, mx.z), float3(mx.x, mx.y, mx.z),
    };
    const int edges[12][2] = {
        {0,1},{2,3},{4,5},{6,7},
        {0,2},{1,3},{4,6},{5,7},
        {0,4},{1,5},{2,6},{3,7},
    };
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    for (int e = 0; e < 12; ++e) {
        float d0 = 0.0, d1 = 0.0;
        float2 a = toPixel(corners[edges[e][0]], d0);
        float2 b = toPixel(corners[edges[e][1]], d1);
        if (d0 <= 0.001 || d1 <= 0.001) continue;
        float m = lineMask(segmentDist(pixel, a, b), 1.0) * 0.55;
        acc.rgb = lerp(acc.rgb, float3(1.0, 0.55, 0.2), m);
        acc.a = max(acc.a, m);
    }
    return acc;
}

float4 blendOver(float4 base, float4 top) {
    float a = top.a;
    float outA = a + base.a * (1.0 - a);
    float3 outRgb = (top.rgb * a + base.rgb * base.a * (1.0 - a)) / max(outA, 1e-5);
    return float4(outRgb, outA);
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    float2 vp = max(uGizmo.gizmoParams.zw, float2(1.0, 1.0));
    float2 rawPixel = input.uv * vp;
    float2 pixel = clamp(rawPixel, float2(0.0, 0.0), max(vp - float2(1.0, 1.0), float2(0.0, 0.0)));
    float inside = (rawPixel.x < 0.0 || rawPixel.y < 0.0 || rawPixel.x >= vp.x || rawPixel.y >= vp.y) ? 0.0 : 1.0;
    float4 result = overlayOutline(pixel);
    result = blendOver(result, overlayGrid(pixel));
    result = blendOver(result, overlaySelectionBounds(pixel));
    result = blendOver(result, overlayGizmo(pixel));
    result.a *= inside;
    return result;
}
