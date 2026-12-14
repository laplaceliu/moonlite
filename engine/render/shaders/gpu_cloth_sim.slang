// MoonLite GPU Verlet Cloth Simulation Compute Shader (Traveler Scarf/Cape, Slang -> WGSL)

struct ClothSimUniforms {
    float4 anchorLeft;      // xyz = left shoulder world pos, w = dt
    float4 anchorRight;     // xyz = right shoulder world pos, w = damping (0.97)
    float4 windVel;         // xyz = wind vector - player velocity drag, w = windStrength
    float4 clothParams;     // x = cols (6), y = rows (16), z = restLenX (0.14), w = restLenY (0.18)
};

struct ClothNode {
    float4 posInvMass;      // xyz = current pos, w = invMass (0 for pinned shoulder row)
    float4 prevPosPad;      // xyz = previous pos, w = rowFrac (0..1)
};

[[vk::binding(0, 0)]] ConstantBuffer<ClothSimUniforms> uCloth;
[[vk::binding(1, 0)]] RWStructuredBuffer<ClothNode> nodes;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint cols = uint(uCloth.clothParams.x);
    uint rows = uint(uCloth.clothParams.y);
    uint total = cols * rows;
    uint idx = tid.x;
    if (idx >= total) return;

    uint c = idx % cols;
    uint r = idx / cols;
    float dt = clamp(uCloth.anchorLeft.w, 0.001, 0.033);
    float damping = uCloth.anchorRight.w;

    ClothNode n = nodes[idx];
    if (r == 0u) {
        // Row 0 pinned smoothly across traveler's shoulders
        float u = (cols > 1u) ? (float(c) / float(cols - 1u)) : 0.5;
        float3 anchor = lerp(uCloth.anchorLeft.xyz, uCloth.anchorRight.xyz, u);
        n.posInvMass = float4(anchor, 0.0);
        n.prevPosPad = float4(anchor, 0.0);
        nodes[idx] = n;
        return;
    }

    float3 pos = n.posInvMass.xyz;
    float3 prev = n.prevPosPad.xyz;
    float3 vel = (pos - prev) * damping;

    // Aerodynamic flutter + global wind + gravity
    float flutter = sin(float(r) * 0.9 + float(c) * 1.3 + pos.x * 2.1 + pos.z * 1.7) * 1.6 * uCloth.windVel.w;
    float3 accel = uCloth.windVel.xyz + float3(0.0, -9.8, 0.0) + float3(flutter, 0.35 * flutter, -flutter * 0.5);
    float3 nextPos = pos + vel + accel * (dt * dt);

    // Structural distance constraint against upper parent node (r - 1)
    uint parentIdx = (r - 1u) * cols + c;
    float3 parentPos = nodes[parentIdx].posInvMass.xyz;
    float3 delta = nextPos - parentPos;
    float dist = length(delta);
    float restY = uCloth.clothParams.w;
    if (dist > 0.0001) {
        nextPos = parentPos + (delta / dist) * min(dist, restY * 1.15);
    }

    // Horizontal constraint against left neighbor (c - 1)
    if (c > 0u) {
        float3 leftPos = nodes[idx - 1u].posInvMass.xyz;
        float3 dx = nextPos - leftPos;
        float dLen = length(dx);
        float restX = uCloth.clothParams.z;
        if (dLen > 0.0001) {
            nextPos = lerp(nextPos, leftPos + (dx / dLen) * restX, 0.35);
        }
    }

    n.prevPosPad = float4(pos, float(r) / max(1.0, float(rows - 1u)));
    n.posInvMass = float4(nextPos, 1.0);
    nodes[idx] = n;
}
