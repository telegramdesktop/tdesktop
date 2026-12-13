#version 440
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(std140,binding=0) uniform Frame {
    vec4 nodes[9];
    vec4 geometry;
    vec4 segments;
    vec4 leftColor;
    vec4 middleColor;
    vec4 rightColor;
};

void main() {
    float position = geometry.w + uv.x * geometry.x;
    vec3 x = position * segments.xyz;
    ivec3 i = ivec3(x);
    vec3 a = vec3(nodes[i.x].x, nodes[i.y].y, nodes[i.z].z);
    vec3 b = vec3(nodes[i.x+1].x, nodes[i.y+1].y, nodes[i.z+1].z);
    vec3 t = fract(x);
    for (int j = 0; j < 3; j++) {
        t -= (t*(1.5+t*(t-1.5))-fract(x)) / (1.5+3.0*t*(t-1.0));
    }
    vec3 h = mix(a, b, t*t*(3.0-2.0*t));
    float y = mix(uv.y, 1.0-uv.y, geometry.y);
    vec3 coverage = clamp((h/geometry.z-y)*segments.w+0.5, 0.0, 1.0);
    vec3 remain = 1.0 - coverage * vec3(1.0, leftColor.w, leftColor.w);
    float split = middleColor.w;
    vec3 rgb = position < split
        ? mix(leftColor.rgb, middleColor.rgb, position / split)
        : mix(middleColor.rgb, rightColor.rgb, (position-split)/(1.0-split));
    color = vec4(rgb, 1.0-remain.x*remain.y*remain.z);
}
