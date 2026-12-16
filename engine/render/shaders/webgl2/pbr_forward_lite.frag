#version 300 es
precision highp float;
precision highp int;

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

layout(std140) uniform bg1_b0 {
    vec4 baseColorFactor;
    vec4 pbrParams;
    vec4 texFlags;
    vec4 normalScalePad;
} uMat;

uniform sampler2D tex_g1_b1;

in vec3 vWorldPos;
in vec3 vWorldNrm;
in vec2 vUv;
in vec4 vColorRoughness;
in vec4 vEmissiveMetal;
in float vAlpha;

out vec4 fragColor;

void main() {
    vec3 N = normalize(vWorldNrm);
    vec3 L = normalize(uFrame.lightDirInt.xyz);
    vec3 albedo = (vColorRoughness.a > 0.0) ? vColorRoughness.rgb : uMat.baseColorFactor.rgb;
    if (uMat.texFlags.x > 0.5) {
        albedo *= texture(tex_g1_b1, vUv).rgb;
    }
    float ndotl = max(dot(N, L), 0.0);
    vec3 lightCol = uFrame.lightColor.rgb * uFrame.lightDirInt.w;

    float hemi = clamp(N.y * 0.5 + 0.5, 0.0, 1.0);
    float metallic = clamp((vEmissiveMetal.a >= 0.0) ? vEmissiveMetal.a : uMat.pbrParams.y, 0.0, 1.0);
    vec3 ambLo = vec3(0.070, 0.085, 0.140);
    vec3 ambHi = vec3(0.230, 0.260, 0.330);
    vec3 ambient = albedo * mix(ambLo, ambHi, hemi) * 1.55;
    vec3 diffuse = albedo * (1.0 - metallic * 0.40) * lightCol * (ndotl * 1.10 + 0.10);
    vec3 sheen = mix(vec3(0.018, 0.032, 0.065), vec3(0.095, 0.125, 0.195), hemi) * metallic * (0.45 + 0.55 * ndotl);
    vec3 emissive = vEmissiveMetal.rgb * 1.15;
    fragColor = vec4(ambient + diffuse + sheen + emissive, vAlpha);
}
