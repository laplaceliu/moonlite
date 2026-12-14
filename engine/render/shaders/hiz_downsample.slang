// MoonLite Hi-Z Conservative Depth Pyramid Compute Shader (Slang -> WGSL)

struct HizUniforms {
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
};

[[vk::binding(0, 0)]] ConstantBuffer<HizUniforms> uHiz;
[[vk::binding(1, 0)]] DepthTexture2D depthSrc;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> hizOut;

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= uHiz.dstWidth || tid.y >= uHiz.dstHeight) {
        return;
    }
    uint sx = min(uHiz.srcWidth - 1u, tid.x * 2u);
    uint sy = min(uHiz.srcHeight - 1u, tid.y * 2u);
    uint sx1 = min(uHiz.srcWidth - 1u, sx + 1u);
    uint sy1 = min(uHiz.srcHeight - 1u, sy + 1u);

    float d0 = depthSrc.Load(int3(int(sx),  int(sy),  0));
    float d1 = depthSrc.Load(int3(int(sx1), int(sy),  0));
    float d2 = depthSrc.Load(int3(int(sx),  int(sy1), 0));
    float d3 = depthSrc.Load(int3(int(sx1), int(sy1), 0));

    // Standard Z (0 near .. 1 far): farthest depth in tile is conservative occluder bound
    float maxD = max(max(d0, d1), max(d2, d3));
    hizOut[tid.y * uHiz.dstWidth + tid.x] = maxD;
}
