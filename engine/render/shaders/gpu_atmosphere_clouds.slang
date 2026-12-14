// MoonLite Physical Sky (Rayleigh + Mie Scattering) + 3D Volumetric Clouds Raymarching + God Rays (Slang -> WGSL)

struct AtmosphereUniforms {
    float4x4 invViewProj;
    float4 cameraPosTime;   // xyz = camPos, w = time
    float4 sunDirInt;       // xyz = dir toward sun, w = sun intensity
    float4 sunColor;        // rgb = sun color, w = timeOfDay (0..24)
    float4 cloudParams;     // x = baseAlt (78), y = topAlt (158), z = windSpeed, w = coverage (0.52)
    float4 screenParams;    // x = width, y = height, z = zNear, w = zFar
};

[[vk::binding(0, 0)]] ConstantBuffer<AtmosphereUniforms> uAtmo;
[[vk::binding(1, 0)]] DepthTexture2D depthTex;

struct VsOut {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
};

[shader("vertex")]
VsOut vs_main(uint vid : SV_VertexID) {
    float2 pos[3] = {
        float2(-1.0, -1.0),
        float2( 3.0, -1.0),
        float2(-1.0,  3.0)
    };
    VsOut o;
    o.clipPos = float4(pos[vid], 0.0, 1.0);
    o.uv = float2(pos[vid].x * 0.5 + 0.5, 0.5 - pos[vid].y * 0.5);
    return o;
}

float hash31(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float noise3d(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = hash31(i + float3(0, 0, 0));
    float n100 = hash31(i + float3(1, 0, 0));
    float n010 = hash31(i + float3(0, 1, 0));
    float n110 = hash31(i + float3(1, 1, 0));
    float n001 = hash31(i + float3(0, 0, 1));
    float n101 = hash31(i + float3(1, 0, 1));
    float n011 = hash31(i + float3(0, 1, 1));
    float n111 = hash31(i + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    return lerp(lerp(nx00, nx10, f.y), lerp(nx01, nx11, f.y), f.z);
}

float cloud_density(float3 p, float baseAlt, float topAlt, float coverage, float time, float windSpeed) {
    float hNorm = (p.y - baseAlt) / max(1.0, topAlt - baseAlt);
    if (hNorm <= 0.0 || hNorm >= 1.0) return 0.0;
    float heightProfile = smoothstep(0.0, 0.22, hNorm) * smoothstep(1.0, 0.65, hNorm);

    float3 q = p * 0.011 + float3(time * 0.035 * windSpeed, 0.0, time * 0.018 * windSpeed);
    float fbm = noise3d(q) * 0.56 + noise3d(q * 2.13 + 7.1) * 0.30 + noise3d(q * 4.27 + 13.4) * 0.14;
    float d = clamp((fbm - (1.0 - coverage)) * 2.6, 0.0, 1.0) * heightProfile;
    return d;
}

float3 eval_physical_sky(float3 rayDir, float3 sunDir, float3 sunCol) {
    float y = clamp(rayDir.y, -0.2, 1.0);
    float sunY = sunDir.y;

    // Rayleigh zenith-to-horizon gradient responding smoothly to sun elevation (Dawn/Noon/GoldenHour/Night)
    float dayFactor    = smoothstep(-0.08, 0.35, sunY);
    float sunsetFactor = exp(-pow((sunY - 0.06) * 5.2, 2.0));

    float3 nightZenith  = float3(0.015, 0.025, 0.065);
    float3 dayZenith    = float3(0.11, 0.34, 0.78);
    float3 sunsetZenith = float3(0.18, 0.22, 0.48);

    float3 nightHoriz   = float3(0.04, 0.06, 0.12);
    float3 dayHoriz     = float3(0.56, 0.76, 0.96);
    float3 sunsetHoriz  = float3(1.15, 0.48, 0.22);

    float3 zenith = lerp(nightZenith, dayZenith, dayFactor);
    zenith = lerp(zenith, sunsetZenith, sunsetFactor * 0.65);

    float3 horizon = lerp(nightHoriz, dayHoriz, dayFactor);
    horizon = lerp(horizon, sunsetHoriz, sunsetFactor * 0.90);

    float rayleighT = pow(1.0 - max(y, 0.0), 3.2);
    float3 sky = lerp(zenith, horizon, rayleighT);

    // Mie forward-scattering solar halo + crisp sun disc
    float cosTheta = max(dot(rayDir, sunDir), 0.0);
    float mieHalo = pow(cosTheta, 10.0) * (0.35 + sunsetFactor * 0.75) + pow(cosTheta, 240.0) * 4.5;
    sky += sunCol * mieHalo * smoothstep(-0.12, 0.05, sunY);

    // Procedural starry night sky when sun is below horizon
    float nightVis = smoothstep(0.05, -0.15, sunY) * smoothstep(0.05, 0.45, y);
    if (nightVis > 0.01) {
        float starCell = hash31(floor(rayDir * 240.0));
        float star = smoothstep(0.992, 0.999, starCell) * nightVis * 2.2;
        sky += float3(0.85, 0.92, 1.0) * star;
    }
    return sky;
}

[shader("fragment")]
float4 fs_main(VsOut input) : SV_Target0 {
    uint2 pix = uint2(clamp(input.uv * uAtmo.screenParams.xy, float2(0.0, 0.0),
                            max(float2(1.0, 1.0), uAtmo.screenParams.xy - 1.0)));
    float depth = depthTex.Load(int3(int(pix.x), int(pix.y), 0));
    bool isSky = (depth >= 0.9998);

    // Reconstruct world-space ray and geometry hit distance from depth buffer
    float2 ndc = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
    float4 farH = mul(uAtmo.invViewProj, float4(ndc, 1.0, 1.0));
    float3 farWorld = farH.xyz / max(0.0001, farH.w);
    float3 rayOrigin = uAtmo.cameraPosTime.xyz;
    float3 rayDir = normalize(farWorld - rayOrigin);

    float maxGeomDist = 900.0;
    if (!isSky) {
        float4 geomH = mul(uAtmo.invViewProj, float4(ndc, depth, 1.0));
        float3 geomWorld = geomH.xyz / max(0.0001, geomH.w);
        maxGeomDist = min(900.0, length(geomWorld - rayOrigin));
    }

    float3 sunDir = normalize(uAtmo.sunDirInt.xyz);
    float3 sunCol = uAtmo.sunColor.rgb;
    float3 skyCol = eval_physical_sky(rayDir, sunDir, sunCol);

    // Volumetric 3D Cloud Raymarching through altitude slab [baseAlt, topAlt]
    float baseAlt = uAtmo.cloudParams.x;
    float topAlt  = uAtmo.cloudParams.y;
    float windSpd = max(0.2, uAtmo.cloudParams.z);
    float cov     = uAtmo.cloudParams.w;
    float time    = uAtmo.cameraPosTime.w;

    float tStart = 0.0;
    float tEnd = maxGeomDist;
    if (abs(rayDir.y) > 0.001) {
        float t0 = (baseAlt - rayOrigin.y) / rayDir.y;
        float t1 = (topAlt - rayOrigin.y) / rayDir.y;
        float slabMin = min(t0, t1);
        float slabMax = max(t0, t1);
        tStart = max(0.0, slabMin);
        tEnd = min(maxGeomDist, slabMax);
    } else if (rayOrigin.y < baseAlt || rayOrigin.y > topAlt) {
        tEnd = -1.0;
    }

    float3 cloudLight = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float cosSun = dot(rayDir, sunDir);
    // Henyey-Greenstein dual-lobe forward scattering (silver lining)
    float hg = 0.45 + 0.55 * (1.0 - 0.56) / pow(max(0.15, 1.0 + 0.56 - 1.5 * cosSun), 1.5);

    if (tEnd > tStart + 1.0) {
        const int kSteps = 14;
        float marchDist = min(tEnd - tStart, 420.0);
        float stepSize = marchDist / float(kSteps);
        float jitter = hash31(float3(float(pix.x), float(pix.y), frac(time))) * stepSize;
        float t = tStart + jitter;

        float sunElev = smoothstep(-0.1, 0.3, sunDir.y);
        float3 ambientCloud = lerp(float3(0.06, 0.08, 0.14), float3(0.45, 0.56, 0.72), sunElev);

        for (int s = 0; s < kSteps; ++s) {
            float3 p = rayOrigin + rayDir * t;
            float dens = cloud_density(p, baseAlt, topAlt, cov, time, windSpd);
            if (dens > 0.005) {
                // Single-step sun shadow sample toward sun for 3D volumetric self-shadowing
                float sunDens = cloud_density(p + sunDir * 14.0, baseAlt, topAlt, cov, time, windSpd);
                float powder = 1.0 - exp(-dens * 3.5);
                float lightEnergy = exp(-sunDens * 2.4) * (0.35 + 0.65 * powder);
                float3 sampleCol = ambientCloud + sunCol * uAtmo.sunDirInt.w * lightEnergy * hg * 0.55;

                float alphaStep = 1.0 - exp(-dens * stepSize * 0.045);
                cloudLight += transmittance * sampleCol * alphaStep;
                transmittance *= (1.0 - alphaStep);
                if (transmittance < 0.04) break;
            }
            t += stepSize;
        }
    }

    // Crepuscular God Rays (Tyndall light shafts when looking toward sun through clouds)
    float godRay = pow(max(cosSun, 0.0), 8.0) * (1.0 - transmittance) * transmittance *
                   smoothstep(-0.05, 0.25, sunDir.y) * 1.4;
    cloudLight += sunCol * godRay;

    if (isSky) {
        // Composite sky + volumetric clouds opaque at far plane
        return float4(cloudLight + skyCol * transmittance, 1.0);
    }

    // Over scene geometry: alpha-blend volumetric cloud fog in front of terrain/canyon walls!
    float cloudAlpha = clamp(1.0 - transmittance, 0.0, 0.96);
    float3 outRgb = cloudAlpha > 0.001 ? (cloudLight / cloudAlpha) : float3(0.0, 0.0, 0.0);
    return float4(outRgb, cloudAlpha);
}
