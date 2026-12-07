#version 440
layout(std140, binding=0) uniform Frame {
    vec4 nodes[21];
    vec4 scales;
    vec4 geometry;
    vec4 color;
};
layout(location=0) out vec4 brush;
layout(location=1) out vec2 iconPosition;

void main() {
    uint layer = uint(gl_InstanceIndex);
    int count = int(layer == 0u ? geometry.z : geometry.w);
    int offset = layer == 0u ? 0 : int(geometry.z);
    int tri = gl_VertexIndex / 3;
    int corner = gl_VertexIndex % 3;
    int step = tri + (corner == 2 ? 1 : 0);
    vec2 pos = vec2(0);
    if (layer == 2u) {
        float angle = 6.2831853 * float(step) / 96.0;
        if (corner != 0) pos = scales.z * vec2(cos(angle), sin(angle));
    } else if (corner != 0 && tri < count * 8) {
        int segment = (step / 8) % count;
        vec4 a = nodes[offset + segment];
        vec4 b = nodes[offset + (segment + 1) % count];
        float t = float(step % 8) / 8.0;
        float s = 1.0 - t;
        float len = (layer == 0u ? 0.23510264 : 0.17553666) * (a.z + b.z) * 0.5;
        vec2 p = a.xy * a.z;
        vec2 q = b.xy * b.z;
        vec2 c = p + len * vec2(-a.y, a.x);
        vec2 d = q - len * vec2(-b.y, b.x);
        pos = (s*s*s*p + 3.0*s*t*(s*c+t*d) + t*t*t*q) * scales[layer];
    }
    gl_Position = vec4(pos.x / geometry.x, pos.y * scales.w / geometry.x, 0, 1);
    brush = vec4(color.rgb, layer == 2u ? 1.0 : 76.0 / 255.0);
    iconPosition = pos / geometry.y;
}
