#version 440
layout(location=0) in vec4 brush;
layout(location=1) in vec2 iconPosition;
layout(location=0) out vec4 color;
void main() {
    if (dot(iconPosition, iconPosition) < 1.0) discard;
    color = brush;
}
