// MoonLite GPU Compute Bullet-Hell Simulation + Shockwave Deflection + Coarse Player Collision

struct BulletSimUniforms {
    float4 playerPosRadius; // xyz = player world pos, w = collision radius
    float4 shockwave;       // xyz = shockwave center, w = radius (0 = inactive)
    float4 simParams;       // x = dt, y = playerInvuln (>0.5 skips hit), z = arenaHalfW, w = arenaHalfD
    uint4 counts;           // x = maxCount, y = 0, z = 0, w = 0
};

struct BulletData {
    float4 posLife;   // xyz = pos, w = life (<=0 dead)
    float4 velRadius; // xyz = vel, w = bullet radius
    float4 colorKind; // rgb = HDR neon color, a = kind (0=enemy, 1=deflected/player, 2=spiral enemy)
};

[[vk::binding(0, 0)]] ConstantBuffer<BulletSimUniforms> uBullet;
[[vk::binding(1, 0)]] RWStructuredBuffer<BulletData> bullets;
[[vk::binding(2, 0)]] RWStructuredBuffer<Atomic<uint>> hitStats; // [0]=playerHits, [1]=deflectedCount

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uBullet.counts.x) return;

    BulletData b = bullets[idx];
    if (b.posLife.w <= 0.0) return;

    float dt = uBullet.simParams.x;
    float3 pos = b.posLife.xyz;
    float3 vel = b.velRadius.xyz;
    float kind = b.colorKind.a;

    // Slight spiral curvature for Boss geometric spiral patterns (kind >= 1.5)
    if (kind > 1.5) {
        float ang = 0.65 * dt;
        float ca = cos(ang);
        float sa = sin(ang);
        vel.xz = float2(vel.x * ca - vel.z * sa, vel.x * sa + vel.z * ca);
    }

    // Shockwave deflection (right-click clears/reflects enemy bullets!)
    if (uBullet.shockwave.w > 0.01 && (kind < 0.5 || kind > 1.5)) {
        float3 d = pos - uBullet.shockwave.xyz;
        d.y = 0.0;
        float dist = length(d);
        if (dist < uBullet.shockwave.w) {
            float3 outDir = (dist > 0.001) ? (d / dist) : float3(0.0, 0.0, 1.0);
            vel = outDir * max(18.0, length(vel) * 1.4);
            b.colorKind = float4(0.25, 1.8, 2.5, 1.0); // Deflected cyan
            b.posLife.w = min(b.posLife.w, 1.2);
            hitStats[1].add(1u);
        }
    }

    pos += vel * dt;

    // Bounds check
    if (abs(pos.x) > uBullet.simParams.z || abs(pos.z) > uBullet.simParams.w) {
        b.posLife.w = 0.0;
        bullets[idx] = b;
        return;
    }

    // GPU-side coarse collision detection against player
    if ((b.colorKind.a < 0.5 || b.colorKind.a > 1.5) && uBullet.simParams.y < 0.5) {
        float3 dp = pos - uBullet.playerPosRadius.xyz;
        dp.y = 0.0;
        float hitR = uBullet.playerPosRadius.w + b.velRadius.w;
        if (dot(dp, dp) <= hitR * hitR) {
            hitStats[0].add(1u);
            b.posLife.w = 0.0;
            bullets[idx] = b;
            return;
        }
    }

    b.posLife = float4(pos, b.posLife.w - dt);
    b.velRadius.xyz = vel;
    bullets[idx] = b;
}
