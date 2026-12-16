#version 300 es
precision highp float;

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aIsMsdf;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;

layout(std140) uniform bg0_b0 {
    vec2 screenSize;
    float pxRange;
    float _pad0;
} uUi;

out vec2 vUv;
out vec4 vColor;
out float vIsMsdf;

void main() {
    vec2 ndc = vec2(
        (aPos.x / max(1.0, uUi.screenSize.x)) * 2.0 - 1.0,
        1.0 - (aPos.y / max(1.0, uUi.screenSize.y)) * 2.0
    );
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUv = aUv;
    vColor = aColor;
    vIsMsdf = aIsMsdf.x;
}
