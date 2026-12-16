#version 300 es
precision highp float;

layout(std140) uniform bg0_b0 {
    vec2 screenSize;
    float pxRange;
    float _pad0;
} uUi;

uniform sampler2D tex_g0_b1;

in vec2 vUv;
in vec4 vColor;
in float vIsMsdf;

out vec4 fragColor;

float median3(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

void main() {
    if (vIsMsdf < 0.5) {
        fragColor = vColor;
        return;
    }
    vec4 tex = texture(tex_g0_b1, vUv);
    if (vIsMsdf < 1.5) {
        float sd = median3(tex.r, tex.g, tex.b);
        float screenPxDist = max(uUi.pxRange, 2.0) * (sd - 0.5);
        float alpha = clamp(screenPxDist + 0.5, 0.0, 1.0);
        fragColor = vec4(vColor.rgb, vColor.a * alpha);
        return;
    }
    fragColor = vec4(vColor.rgb, vColor.a * tex.a);
}
