// MoonLite GPU Compute Particle Simulation (Gravity + Ground Bounce + Shockwave Repulsion)

struct ParticleSimUniforms {
    float dt;
    float gravity;
    float bounce;
    uint maxCount;
    float4 shockwaveCenterRadius; // xyz = world center, w = radius (0 = inactive)
    float4 shockwaveParams;       // x = strength, y = drag, z = time, w = pad
};

struct ParticleData {
    float4 posLife;    // xyz = world position, w = remaining life (<=0 dead)
    float4 velMaxLife; // xyz = velocity, w = initial max life
    float4 colorSize;  // rgb = HDR emissive color, a = quad size
};

[[vk::binding(0, 0)]] ConstantBuffer<ParticleSimUniforms> uSim;
[[vk::binding(1, 0)]] RWStructuredBuffer<ParticleData> particles;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uSim.maxCount) return;

    ParticleData p = particles[idx];
    if (p.posLife.w <= 0.0) return;

    float dt = uSim.dt;
    float3 pos = p.posLife.xyz;
    float3 vel = p.velMaxLife.xyz;

    // Gravity
    vel.y += uSim.gravity * dt;

    // Radial shockwave repulsion
    if (uSim.shockwaveCenterRadius.w > 0.01 && uSim.shockwaveParams.x > 0.01) {
        float3 toP = pos - uSim.shockwaveCenterRadius.xyz;
        float dist = length(toP);
        if (dist < uSim.shockwaveCenterRadius.w) {
            float falloff = 1.0 - (dist / uSim.shockwaveCenterRadius.w);
            float3 dir = (dist > 0.001) ? (toP / dist) : float3(0.0, 1.0, 0.0);
            vel += (dir * uSim.shockwaveParams.x + float3(0.0, uSim.shockwaveParams.x * 0.45, 0.0)) * falloff * dt * 12.0;
        }
    }

    // Integrate & air drag
    float drag = clamp(1.0 - uSim.shockwaveParams.y * dt, 0.0, 1.0);
    vel *= drag;
    pos += vel * dt;

    // Ground plane collision & spark bounce (y = 0.05)
    if (pos.y < 0.05) {
        pos.y = 0.05;
        if (vel.y < 0.0) {
            vel.y = -vel.y * uSim.bounce;
            vel.x *= 0.78;
            vel.z *= 0.78;
        }
    }

    p.posLife = float4(pos, p.posLife.w - dt);
    p.velMaxLife.xyz = vel;
    particles[idx] = p;
}
