#version 440
layout(location=0) out vec2 uv;
void main() {
    uv = vec2((uint(gl_VertexIndex) << 1u) & 2u, uint(gl_VertexIndex) & 2u);
    gl_Position = vec4(uv * 2.0 - 1.0, 0, 1);
}
