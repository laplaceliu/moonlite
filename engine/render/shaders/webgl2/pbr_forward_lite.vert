#version 300 es
precision highp float;
precision highp int;

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;

layout(std140) uniform bg0_b0 {
    mat4 viewProj;
    mat4 viewMat;
    mat4 shadowViewProj[4];
    mat4 spotViewProj[8];
    vec4 cascadeSplits;
    vec4 cameraPosTime;
    vec4 lightDirInt;
    vec4 lightColor;
    uvec4 screenCluster;
    vec4 clipNearFar;
} uFrame;

uniform int uFirstInstance;
uniform sampler2D tex_g2_b0; // Instances RGBA32F (128x256: 16 instances/row * 8 texels)
uniform sampler2D tex_g2_b1; // VisibleIndices R32F (128x32)
uniform sampler2D tex_g2_b4; // BoneMatrices RGBA32F (4x256: 1 bone/row)

out vec3 vWorldPos;
out vec3 vWorldNrm;
out vec2 vUv;
out vec4 vColorRoughness;
out vec4 vEmissiveMetal;
out float vAlpha;

vec4 fetchInstanceTexel(int instIdx, int col) {
    int x = (instIdx & 15) * 8 + col;
    int y = instIdx >> 4;
    return texelFetch(tex_g2_b0, ivec2(x, y), 0);
}

mat4 fetchBoneMatrix(int boneIdx) {
    int b = clamp(boneIdx, 0, 255);
    return mat4(
        texelFetch(tex_g2_b4, ivec2(0, b), 0),
        texelFetch(tex_g2_b4, ivec2(1, b), 0),
        texelFetch(tex_g2_b4, ivec2(2, b), 0),
        texelFetch(tex_g2_b4, ivec2(3, b), 0)
    );
}

void main() {
    int iid = uFirstInstance + gl_InstanceID;
    int realIdx;
    if (iid < 2048) {
        realIdx = int(texelFetch(tex_g2_b1, ivec2(iid & 127, iid >> 7), 0).r + 0.5);
    } else {
        realIdx = iid - 2048;
    }

    mat4 model = mat4(
        fetchInstanceTexel(realIdx, 0),
        fetchInstanceTexel(realIdx, 1),
        fetchInstanceTexel(realIdx, 2),
        fetchInstanceTexel(realIdx, 3)
    );
    vec4 colorRoughness = fetchInstanceTexel(realIdx, 5);
    vec4 emissiveMetal = fetchInstanceTexel(realIdx, 6);
    vec4 extraParams = fetchInstanceTexel(realIdx, 7);

    if (extraParams.y > 0.5) {
        model = model * fetchBoneMatrix(int(extraParams.y + 0.5));
    }

    vec4 wp = model * vec4(aPos, 1.0);
    vec3 wn = mat3(model) * aNormal;
    vWorldPos = wp.xyz;
    vWorldNrm = normalize(wn);
    vUv = aUv;
    vColorRoughness = colorRoughness;
    vEmissiveMetal = emissiveMetal;
    vAlpha = clamp(extraParams.x, 0.0, 1.0);

    vec4 clip = uFrame.viewProj * wp;
    clip.z = clip.z * 2.0 - clip.w;
    gl_Position = clip;
}
