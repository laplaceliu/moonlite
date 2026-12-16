#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform bg0_b0 {
    vec4 cameraPos;
    vec4 cameraForward;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 selectedOrigin;
    vec4 selectedScale;
    vec4 gizmoParams;
    uint selectedEntityBits;
    uint gridEnabled;
    uint outlineEnabled;
    uint _pad;
} uGizmo;

uniform sampler2D tex_g0_b1; // RGBA8-encoded pick texture

in vec2 vUv;
out vec4 fragColor;

vec4 overlayGrid(vec2 pixel) {
    vec2 vp = max(uGizmo.gizmoParams.zw, vec2(1.0, 1.0));
    vec2 ndc = vec2((pixel.x / vp.x) * 2.0 - 1.0, 1.0 - (pixel.y / vp.y) * 2.0);
    float tanHalf = max(0.01, uGizmo.cameraForward.w);
    float aspect = max(0.01, uGizmo.cameraRight.w);
    vec3 ray = normalize(uGizmo.cameraForward.xyz +
                         uGizmo.cameraRight.xyz * (ndc.x * tanHalf * aspect) +
                         uGizmo.cameraUp.xyz * (ndc.y * tanHalf));
    float rayY = ray.y < 0.0 ? -max(abs(ray.y), 1e-5) : max(abs(ray.y), 1e-5);
    float t = -uGizmo.cameraPos.y / rayY;
    vec3 hit = uGizmo.cameraPos.xyz + ray * t;
    vec2 coord = hit.xz;
    vec2 fw = max(fwidth(coord), vec2(1e-5, 1e-5));

    vec2 minorCell = abs(fract(coord - 0.5) - 0.5) / fw;
    float minorLine = min(minorCell.x, minorCell.y);
    float aMinor = (1.0 - min(minorLine, 1.0)) * 0.28;

    vec2 majorCoord = coord * 0.1;
    vec2 majorFw = fw * 0.1;
    vec2 majorCell = abs(fract(majorCoord - 0.5) - 0.5) / max(majorFw, vec2(1e-5, 1e-5));
    float majorLine = min(majorCell.x, majorCell.y);
    float aMajor = (1.0 - min(majorLine, 1.0)) * 0.55;

    float fade = clamp(exp(-t * 0.012), 0.0, 1.0);
    float alpha = max(aMinor, aMajor) * fade;
    vec3 color = aMajor > aMinor ? vec3(0.42, 0.55, 0.72) : vec3(0.28, 0.34, 0.42);
    float valid = (uGizmo.gridEnabled == 0u ? 0.0 : 1.0) *
                  (abs(ray.y) < 1e-5 ? 0.0 : 1.0) *
                  (abs(uGizmo.cameraPos.y) < 1e-4 ? 0.0 : 1.0) *
                  (t <= 0.0 ? 0.0 : 1.0);
    return vec4(color, alpha * valid);
}

uint readPickId(ivec2 p) {
    vec4 c = texelFetch(tex_g0_b1, p, 0);
    uvec4 u = uvec4(round(c * 255.0));
    return u.x | (u.y << 8u) | (u.z << 16u) | (u.w << 24u);
}

vec4 overlayOutline(vec2 pixel) {
    if (uGizmo.outlineEnabled == 0u || uGizmo.selectedEntityBits == 0u) {
        return vec4(0.0);
    }
    ivec2 vp = ivec2(max(uGizmo.gizmoParams.zw, vec2(1.0, 1.0)));
    ivec2 p = ivec2(clamp(pixel, vec2(0.0), vec2(float(vp.x - 1), float(vp.y - 1))));
    uint center = readPickId(p);
    if (center != uGizmo.selectedEntityBits) return vec4(0.0);
    bool edge = false;
    ivec2 offs[4] = ivec2[4](ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1));
    for (int i = 0; i < 4; ++i) {
        ivec2 q = clamp(p + offs[i], ivec2(0), vp - ivec2(1));
        if (readPickId(q) != center) edge = true;
    }
    if (!edge) return vec4(0.0);
    return vec4(1.0, 0.72, 0.22, 0.95);
}

void main() {
    vec2 vp = max(uGizmo.gizmoParams.zw, vec2(1.0, 1.0));
    vec2 pixel = vUv * vp;
    vec4 acc = overlayGrid(pixel);
    vec4 outCol = overlayOutline(pixel);
    acc.rgb = mix(acc.rgb, outCol.rgb, outCol.a);
    acc.a = max(acc.a, outCol.a);
    fragColor = acc;
}
