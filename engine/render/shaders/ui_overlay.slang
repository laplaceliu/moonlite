// MoonLite 2D Orthogonal UI & MSDF Text Overlay Shader (Slang -> WGSL)

struct UiUniforms {
    float2 screenSize;
    float pxRange;
    float _pad0;
};

struct UiVertex {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
    float  isMsdf : TEXCOORD1;
};

struct UiVarying {
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : COLOR0;
    float  isMsdf  : TEXCOORD1;
};

[[vk::binding(0, 0)]] ConstantBuffer<UiUniforms> uUi;
[[vk::binding(1, 0)]] Texture2D<float4> msdfAtlas;
[[vk::binding(2, 0)]] SamplerState uiSampler;

[shader("vertex")]
UiVarying vs_main(UiVertex input) {
    UiVarying out;
    float2 ndc = float2((input.pos.x / max(1.0, uUi.screenSize.x)) * 2.0 - 1.0,
                        1.0 - (input.pos.y / max(1.0, uUi.screenSize.y)) * 2.0);
    out.clipPos = float4(ndc, 0.0, 1.0);
    out.uv = input.uv;
    out.color = input.color;
    out.isMsdf = input.isMsdf;
    return out;
}

float median3(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

[shader("fragment")]
float4 fs_main(UiVarying input) : SV_Target0 {
    // Solid color panels/rects skip the font atlas fetch entirely (significant on software rasterizers).
    if (input.isMsdf < 0.5) {
        return input.color;
    }
    float4 tex = msdfAtlas.SampleLevel(uiSampler, input.uv, 0.0);
    if (input.isMsdf < 1.5) {
        float sd = median3(tex.r, tex.g, tex.b);
        float screenPxDist = max(uUi.pxRange, 2.0) * (sd - 0.5);
        float alpha = clamp(screenPxDist + 0.5, 0.0, 1.0);
        return float4(input.color.rgb, input.color.a * alpha);
    }
    // TTF glyph atlas: RGB is white coverage, alpha stores the rasterized glyph mask.
    return float4(input.color.rgb, input.color.a * tex.a);
}
