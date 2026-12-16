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

uniform sampler2D tex_g0_b3;

in vec2 vNdc;
out vec4 fragColor;

const float PI = 3.14159265359;

void main() {
    float aspect = float(max(uFrame.screenCluster.x, 1u)) / float(max(uFrame.screenCluster.y, 1u));
    float tanHalfFov = 0.57735027;
    vec3 viewDir = normalize(vec3(vNdc.x * aspect * tanHalfFov, vNdc.y * tanHalfFov, -1.0));
    vec3 right = vec3(uFrame.viewMat[0][0], uFrame.viewMat[0][1], uFrame.viewMat[0][2]);
    vec3 up    = vec3(uFrame.viewMat[1][0], uFrame.viewMat[1][1], uFrame.viewMat[1][2]);
    vec3 back  = vec3(uFrame.viewMat[2][0], uFrame.viewMat[2][1], uFrame.viewMat[2][2]);
    vec3 worldDir = normalize(right * viewDir.x + up * viewDir.y + back * viewDir.z);

    float phi = atan(worldDir.z, worldDir.x);
    float theta = asin(clamp(worldDir.y, -1.0, 1.0));
    vec2 uv = vec2(phi / (2.0 * PI) + 0.5, 0.5 - theta / PI);
    vec3 sky = texture(tex_g0_b3, uv).rgb * max(0.25, uFrame.lightColor.w);
    fragColor = vec4(sky, 1.0);
}
