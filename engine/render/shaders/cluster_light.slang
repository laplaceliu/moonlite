// MoonLite Clustered Light Culling Compute Shader (Slang -> WGSL)

struct ClusterConfig {
    float4x4 invProj;
    uint4 gridDim; // x=16, y=9, z=24, w=lightCount
    float zNear;
    float zFar;
    float _pad0;
    float _pad1;
};

struct PointLightData {
    float4 posRadius;      // xyz = view-space position, w = radius
    float4 colorInt;       // rgb = color, w = intensity
    float4 directionCone;  // xyz = view-space spot direction, w = outer cone cosine
    float4 coneParams;     // x = inner cone cosine, y = castShadow, z = shadow slot
};

struct ClusterLightList {
    uint count;
    uint indices[63];
};

[[vk::binding(0, 0)]] ConstantBuffer<ClusterConfig> uCfg;
[[vk::binding(1, 0)]] StructuredBuffer<PointLightData> lights;
[[vk::binding(2, 0)]] RWStructuredBuffer<ClusterLightList> clusterGrid;

[shader("compute")]
[numthreads(4, 4, 4)]
void cs_main(uint3 cid : SV_DispatchThreadID) {
    if (cid.x >= uCfg.gridDim.x || cid.y >= uCfg.gridDim.y || cid.z >= uCfg.gridDim.z) {
        return;
    }

    uint clusterIdx = cid.x + cid.y * uCfg.gridDim.x + cid.z * uCfg.gridDim.x * uCfg.gridDim.y;
    float sliceRatio = float(cid.z) / float(uCfg.gridDim.z);
    float nextRatio = float(cid.z + 1) / float(uCfg.gridDim.z);
    float z0 = -uCfg.zNear * pow(uCfg.zFar / uCfg.zNear, sliceRatio);
    float z1 = -uCfg.zNear * pow(uCfg.zFar / uCfg.zNear, nextRatio);

    uint count = 0;
    uint lightCount = uCfg.gridDim.w;
    for (uint li = 0; li < lightCount && count < 63; ++li) {
        PointLightData l = lights[li];
        float minZ = min(z0, z1);
        float maxZ = max(z0, z1);
        if (l.posRadius.z + l.posRadius.w >= minZ && l.posRadius.z - l.posRadius.w <= maxZ) {
            clusterGrid[clusterIdx].indices[count] = li;
            count += 1;
        }
    }
    clusterGrid[clusterIdx].count = count;
}
