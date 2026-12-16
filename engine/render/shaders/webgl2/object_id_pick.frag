#version 300 es
precision highp float;
precision highp int;

flat in uint vEntityBits;
out vec4 fragColor;

void main() {
    uint b0 = vEntityBits & 0xFFu;
    uint b1 = (vEntityBits >> 8u) & 0xFFu;
    uint b2 = (vEntityBits >> 16u) & 0xFFu;
    uint b3 = (vEntityBits >> 24u) & 0xFFu;
    fragColor = vec4(float(b0), float(b1), float(b2), float(b3)) / 255.0;
}
