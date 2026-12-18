#version 450
layout(location=0) in vec3 fragWorldPosition;
layout(location=1) in vec3 fragWorldNormal;
layout(location=0) out vec4 outColor;

layout(set=0, binding=0, std140) uniform Scene {
    mat4 viewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 directionalColor; // RGB + intensity
    vec4 ambientColor;     // RGB + intensity
    ivec4 counts;          // x: point count, y: spot count
} scene;
struct PointLight {
    vec4 positionIntensity;
    vec4 color;
};
layout(set=0, binding=1, std430) readonly buffer PointLights {
    PointLight lights[]; // runtime-sized array in storage buffer
} points;
struct SpotLight {
    vec4 positionIntensity;
    vec4 directionInner;  // XYZ light ray direction, W cos(inner)
    vec4 colorOuter;      // RGB, W cos(outer)
};
layout(set=0, binding=2, std430) readonly buffer SpotLights {
    SpotLight lights[]; // runtime-sized array in storage buffer
} spots;
layout(set=1, binding=0, std140) uniform Model {
    mat4 model;
    vec4 albedo;
    vec4 specular; // RGB + shininess
} material;

vec3 blinnPhong(vec3 radiance, vec3 N, vec3 L, vec3 V) {
    float diffuse = max(dot(N, L), 0.0);
    vec3 result = material.albedo.rgb * radiance * diffuse;
    if (diffuse > 0.0) {
        vec3 H = normalize(L + V);
        float highlight = pow(max(dot(N, H), 0.0), material.specular.a);
        result += material.specular.rgb * radiance * highlight;
    }
    return result;
}

void main() {
    vec3 N = normalize(fragWorldNormal);
    vec3 V = normalize(scene.cameraPosition.xyz - fragWorldPosition);
    vec3 color = scene.ambientColor.rgb * scene.ambientColor.a * material.albedo.rgb;

    vec3 direction = scene.lightDirection.xyz;
    if (length(direction) > 0.00001) {
        vec3 L = -normalize(direction);
        color += blinnPhong(scene.directionalColor.rgb * scene.directionalColor.a, N, L, V);
    }

    for (int i = 0; i < scene.counts.x; ++i) {
        PointLight p = points.lights[i];
        vec3 delta = p.positionIntensity.xyz - fragWorldPosition;
        float distSq = max(dot(delta, delta), 0.0025);
        vec3 L = normalize(delta);
        vec3 radiance = p.color.rgb * p.positionIntensity.w / distSq;
        color += blinnPhong(radiance, N, L, V);
    }

    for (int i = 0; i < scene.counts.y; ++i) {
        SpotLight s = spots.lights[i];
        vec3 delta = s.positionIntensity.xyz - fragWorldPosition;
        float distSq = max(dot(delta, delta), 0.0025);
        vec3 L = normalize(delta);
        vec3 ray = s.directionInner.xyz;
        if (length(ray) < 0.00001) continue;
        float theta = dot(normalize(ray), -L); // from source towards fragment
        // Smooth-edged cone. With identical angles, transition becomes sharp.
        float t = clamp((theta - s.colorOuter.w) /
                        max(s.directionInner.w - s.colorOuter.w, 0.00001), 0.0, 1.0);
        float cone = t * t * (3.0 - 2.0 * t);
        vec3 radiance = s.colorOuter.rgb * s.positionIntensity.w * cone / distSq;
        color += blinnPhong(radiance, N, L, V);
    }
    outColor = vec4(color, 1.0);
}
