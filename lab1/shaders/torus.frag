#version 450

layout(location = 0) in vec3 fragNormal;
layout(location = 0) out vec4 outColor;

void main() {
    vec3 normal = normalize(fragNormal);
    vec3 light = normalize(vec3(0.45, 0.8, 1.0));
    float brightness = 0.25 + 0.75 * max(dot(normal, light), 0.0);
    vec3 baseColor = vec3(0.25, 0.65, 0.94);
    outColor = vec4(baseColor * brightness, 1.0);
}
