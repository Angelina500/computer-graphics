#version 450
layout(location=0) in vec3 fragWorldPosition;
layout(location=1) in vec3 fragWorldNormal;
layout(location=2) in vec2 fragUV;
layout(location=0) out vec4 outColor;

layout(set=0, binding=0, std140) uniform Scene {
    mat4 viewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 directionalColor; // RGB and intensity
    vec4 ambientColor; // RGB and intensity
    ivec4 counts; // point, spot
    mat4 lightViewProjection;
} scene;
layout(set=0, binding=3) uniform sampler2DShadow shadowMap;

float sunVisibility(vec3 position) {
    if (scene.counts.z == 0) return 1.0;
    vec4 clip = scene.lightViewProjection * vec4(position, 1.0);
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1))) || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;
    return texture(shadowMap, vec3(uv, ndc.z));
}

struct PointLight {
    vec4 positionIntensity;
    vec4 color;
};
layout(set=0, binding=1, std430) readonly buffer PointLights {
    PointLight lights[];
} points;
struct SpotLight {
    vec4 positionIntensity;
    vec4 directionInner; // XYZ ray direction, W cos(inner angle)
    vec4 colorOuter; // RGB, W cos(outer angle)
};
layout(set=0, binding=2, std430) readonly buffer SpotLights {
    SpotLight lights[];
} spots;

// The C++ descriptor for this UBO is UNIFORM_BUFFER_DYNAMIC.
layout(set=1, binding=0, std140) uniform Model {
    mat4 model;
    vec4 albedo;
    vec4 specular;
    vec4 emissive;
} material;
layout(set=1, binding=1) uniform sampler2D albedoMap;
layout(set=1, binding=2) uniform sampler2D specularMap;
layout(set=1, binding=3) uniform sampler2D emissiveMap;

// Controls come through push constants, not the dynamic Model UBO.
layout(push_constant) uniform Sampling {
    vec4 parameters; // time, warp strength, second-sample mix, tiling
    ivec4 flags; // flags.x: animated/nontrivial sampling enabled
} effect;

vec3 diffuseAlbedo(vec2 uv) {
    vec3 base = texture(albedoMap, uv).rgb;
    if (effect.flags.x != 0) {
        float t = effect.parameters.x;
        float warp = effect.parameters.y;
        vec2 warped = uv + warp * vec2(sin(13.0 * uv.y + t * 1.7),
                                       cos(10.0 * uv.x - t * 1.3));
        vec3 sampleOne = texture(albedoMap, warped).rgb;
        vec3 sampleTwo = texture(albedoMap, warped * 1.8 + vec2(t * 0.08, -t * 0.05)).rgb;
        float brightness = 0.78 + 0.22 * sin(t * 1.9 + uv.x * 18.0);
        base = mix(sampleOne, sampleTwo, clamp(effect.parameters.z, 0.0, 1.0)) * brightness;
    }
    return base * material.albedo.rgb;
}

vec3 blinnPhong(vec3 radiance, vec3 N, vec3 L, vec3 V,
                vec3 albedo, vec3 specular) {
    float diff = max(dot(N, L), 0.0);
    vec3 result = radiance * albedo * diff;
    if (diff > 0.0) {
        vec3 H = normalize(L + V);
        float highlight = pow(max(dot(N, H), 0.0), material.specular.a);
        result += radiance * specular * highlight;
    }
    return result;
}

void main() {
    vec2 uv = fragUV * effect.parameters.w;
    vec3 albedo = diffuseAlbedo(uv);
    vec3 specular = texture(specularMap, uv).rgb * material.specular.rgb;
    vec3 emissive = texture(emissiveMap, uv).rgb * material.emissive.x;
    vec3 N = normalize(fragWorldNormal);
    vec3 V = normalize(scene.cameraPosition.xyz - fragWorldPosition);

    vec3 color = scene.ambientColor.rgb * scene.ambientColor.a * albedo;
    if (length(scene.lightDirection.xyz) > 0.00001) {
        vec3 L = -normalize(scene.lightDirection.xyz);
        color += sunVisibility(fragWorldPosition) * blinnPhong(scene.directionalColor.rgb * scene.directionalColor.a,
                            N, L, V, albedo, specular);
    }
    for (int i = 0; i < scene.counts.x; ++i) {
        PointLight p = points.lights[i];
        vec3 delta = p.positionIntensity.xyz - fragWorldPosition;
        float distSq = max(dot(delta, delta), 0.0025);
        vec3 L = normalize(delta);
        vec3 radiance = p.color.rgb * p.positionIntensity.w / distSq;
        color += blinnPhong(radiance, N, L, V, albedo, specular);
    }
    for (int i = 0; i < scene.counts.y; ++i) {
        SpotLight s = spots.lights[i];
        vec3 delta = s.positionIntensity.xyz - fragWorldPosition;
        float distSq = max(dot(delta, delta), 0.0025);
        vec3 L = normalize(delta);
        if (length(s.directionInner.xyz) < 0.00001) continue;
        float theta = dot(normalize(s.directionInner.xyz), -L);
        float blend = clamp((theta - s.colorOuter.w) /
                     max(s.directionInner.w - s.colorOuter.w, 0.00001), 0.0, 1.0);
        float cone = blend * blend * (3.0 - 2.0 * blend);
        vec3 radiance = s.colorOuter.rgb * s.positionIntensity.w * cone / distSq;
        color += blinnPhong(radiance, N, L, V, albedo, specular);
    }

    // Emissive map is added AFTER lighting: it glows even with zero lights.
    color += emissive;
    outColor = vec4(color, 1.0);
}
