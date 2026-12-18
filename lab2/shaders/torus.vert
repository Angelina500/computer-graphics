#version 450
layout(location=0) in vec3 inPosition;
layout(location=1) in vec3 inNormal;

layout(set=0, binding=0, std140) uniform Scene {
    mat4 viewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 directionalColor;
    vec4 ambientColor;
    ivec4 counts;
} scene;
layout(set=1, binding=0, std140) uniform Model {
    mat4 model;
    vec4 albedo;
    vec4 specular;
} material;

layout(location=0) out vec3 fragWorldPosition;
layout(location=1) out vec3 fragWorldNormal;

void main() {
    vec4 worldPos = material.model * vec4(inPosition, 1.0);
    // Correct for arbitrary affine transforms (including non-uniform scale).
    fragWorldNormal = normalize(transpose(inverse(mat3(material.model))) * inNormal);
    fragWorldPosition = worldPos.xyz;
    gl_Position = scene.viewProjection * worldPos;
}
