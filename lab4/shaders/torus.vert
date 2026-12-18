#version 450
layout(location=0) in vec3 inPosition;
layout(location=1) in vec3 inNormal;
layout(location=2) in vec2 inUV;

layout(set=0, binding=0, std140) uniform Scene {
    mat4 viewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 directionalColor;
    vec4 ambientColor;
    ivec4 counts;
    mat4 lightViewProjection;
} scene;
layout(set=1, binding=0, std140) uniform Model {
    mat4 model;
    vec4 albedo;
    vec4 specular;
    vec4 emissive;
} material;

layout(location=0) out vec3 fragWorldPosition;
layout(location=1) out vec3 fragWorldNormal;
layout(location=2) out vec2 fragUV;

void main() {
    vec4 world = material.model * vec4(inPosition, 1.0);
    fragWorldPosition = world.xyz;
    fragWorldNormal = normalize(transpose(inverse(mat3(material.model))) * inNormal);
    fragUV = inUV;
    gl_Position = scene.viewProjection * world;
}
