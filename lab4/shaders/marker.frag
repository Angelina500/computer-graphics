#version 450
layout(location=0) out vec4 outColor;
layout(push_constant) uniform Marker {
    mat4 mvp;
    vec4 color;
} marker;
void main() { outColor = marker.color; } // deliberately unlit
