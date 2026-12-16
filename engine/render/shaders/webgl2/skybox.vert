#version 300 es
precision highp float;

out vec2 vNdc;

void main() {
    float x = (gl_VertexID == 1) ? 3.0 : -1.0;
    float y = (gl_VertexID == 2) ? 3.0 : -1.0;
    vNdc = vec2(x, y);
    gl_Position = vec4(x, y, 1.0, 1.0);
}
