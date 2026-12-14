// MoonLite GPU Compute Swarm AI (Flow-Field + Boids Separation + Shockwave Knockback)

struct SwarmSimUniforms {
    float4 playerPosDt;    // xyz = player world pos, w = dt
    float4 arenaBounds;    // x = minX, y = maxX, z = minZ, w = maxZ
    float4 shockwave;      // xyz = shockwave center, w = radius (0 = inactive)
    float4 shockwavePower; // x = pushForce, y = damage, z = moveSpeed, w = sepRadius
    uint4 counts;          // x = agentCount, y = frameSeed, z = 0, w = 0
};

struct SwarmAgent {
    float4 posHp;      // xyz = world pos, w = hp (<=0 dead)
    float4 velScale;   // xyz = velocity, w = visual scale
    float4 colorState; // rgb = HDR emissive core color, a = hitFlash
};

[[vk::binding(0, 0)]] ConstantBuffer<SwarmSimUniforms> uSwarm;
[[vk::binding(1, 0)]] RWStructuredBuffer<SwarmAgent> agents;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint count = uSwarm.counts.x;
    if (idx >= count) return;

    SwarmAgent a = agents[idx];
    if (a.posHp.w <= 0.0) return;

    float dt = uSwarm.playerPosDt.w;
    float3 pos = a.posHp.xyz;
    float3 vel = a.velScale.xyz;

    // 1. Flow-field / target seeking toward player with flanking swirl
    float3 toPlayer = uSwarm.playerPosDt.xyz - pos;
    toPlayer.y = 0.0;
    float distToPlayer = max(0.001, length(toPlayer));
    float3 seekDir = toPlayer / distToPlayer;
    float3 tangent = float3(-seekDir.z, 0.0, seekDir.x);
    float swirl = ((idx & 1u) == 0u ? 1.0 : -1.0) * 0.28 * clamp(distToPlayer / 10.0, 0.0, 1.0);
    float3 desired = normalize(seekDir + tangent * swirl) * uSwarm.shockwavePower.z;

    // 2. Local Boids separation against 16 strided neighbors (O(1) per thread)
    float3 sep = float3(0.0, 0.0, 0.0);
    float sepR = max(0.3, uSwarm.shockwavePower.w);
    float sepR2 = sepR * sepR;
    uint stride = max(1u, count / 16u);
    uint base = (idx + uSwarm.counts.y * 7u) % count;
    for (uint s = 0u; s < 16u; ++s) {
        uint j = (base + s * stride) % count;
        if (j == idx) continue;
        SwarmAgent other = agents[j];
        if (other.posHp.w <= 0.0) continue;
        float3 d = pos - other.posHp.xyz;
        d.y = 0.0;
        float d2 = dot(d, d);
        if (d2 > 0.0001 && d2 < sepR2) {
            sep += d * ((sepR2 - d2) / (d2 + 0.08));
        }
    }

    float3 steer = (desired - vel) * 3.5 + sep * 4.5;
    vel += steer * dt;

    // 3. Shockwave knockback & damage
    if (uSwarm.shockwave.w > 0.01) {
        float3 fromSw = pos - uSwarm.shockwave.xyz;
        fromSw.y = 0.0;
        float swDist = length(fromSw);
        if (swDist < uSwarm.shockwave.w) {
            float falloff = 1.0 - (swDist / uSwarm.shockwave.w);
            float3 pushDir = (swDist > 0.001) ? (fromSw / swDist) : float3(1.0, 0.0, 0.0);
            vel += pushDir * uSwarm.shockwavePower.x * falloff;
            a.posHp.w -= uSwarm.shockwavePower.y * falloff;
            a.colorState.a = 1.0;
        }
    }

    // Clamp speed & integrate
    float spd = length(vel.xz);
    float maxSpd = uSwarm.shockwavePower.z * 2.2;
    if (spd > maxSpd) {
        vel.xz *= (maxSpd / spd);
    }
    pos.x = clamp(pos.x + vel.x * dt, uSwarm.arenaBounds.x, uSwarm.arenaBounds.y);
    pos.z = clamp(pos.z + vel.z * dt, uSwarm.arenaBounds.z, uSwarm.arenaBounds.w);
    pos.y = 0.35 + 0.10 * sin(uSwarm.counts.y * 0.08 + float(idx) * 0.37);

    a.posHp.xyz = pos;
    a.velScale.xyz = vel;
    a.colorState.a = max(0.0, a.colorState.a - dt * 4.0);
    agents[idx] = a;
}
