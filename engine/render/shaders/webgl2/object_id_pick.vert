#version 300 es
precision highp float;
precision highp int;

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;

layout(std140) uniform bg0_b0 {
    mat4 viewProj;
} uPick;

uniform int uFirstInstance;
uniform sampler2D tex_g1_b0; // Instances RGBA32F (128x256)
uniform sampler2D tex_g1_b1; // VisibleIndices R32F (128x32)
uniform sampler2D tex_g1_b2; // EntityIds R32F (128x32)

flat out uint vEntityBits;

vec4 fetchInstanceTexel(int instIdx, int col) {
    int x = (instIdx & 15) * 8 + col;
    int y = instIdx >> 4;
    return texelFetch(tex_g1_b0, ivec2(x, y), 0);
}

void main() {
    int iid = uFirstInstance + gl_InstanceID;
    int realIdx = int(texelFetch(tex_g1_b1, ivec2(iid & 127, iid >> 7), 0).r + 0.5);
    mat4 model = mat4(
        fetchInstanceTexel(realIdx, 0),
        fetchInstanceTexel(realIdx, 1),
        fetchInstanceTexel(realIdx, 2),
        fetchInstanceTexel(realIdx, 3)
    );
    vec4 wp = model * vec4(aPos, 1.0);
    vec4 clip = uPick.viewProj * wp;
    clip.z = clip.z * 2.0 - clip.w;
    gl_Position = clip;
    vEntityBits = floatBitsToUint(texelFetch(tex_g1_b2, ivec2(realIdx & 127, realIdx >> 7), 0).r);
}
