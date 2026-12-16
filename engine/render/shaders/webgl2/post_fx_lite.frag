#version 300 es
precision highp float;

layout(std140) uniform bg0_b0 {
    uvec4 sizeAndFlags; // x=width, y=height, z=gtao(float bits), w=bloom(float bits)
    vec4 tonemapParams; // x=exposure, y=zNear, z=zFar, w=ssr
} uPost;

uniform sampler2D tex_g0_b1;

in vec2 vUv;
out vec4 fragColor;

void main() {
    vec3 hdr = texture(tex_g0_b1, vUv).rgb;
    vec3 x = max(hdr * uPost.tonemapParams.x, vec3(0.0));
    vec3 t = clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), vec3(0.0), vec3(1.0));
    vec3 srgb = t * (t * (t * 0.305306011 + 0.682171111) + 0.012522878);
    fragColor = vec4(clamp(srgb, vec3(0.0), vec3(1.0)), 1.0);
}
