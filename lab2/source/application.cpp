#include "application.hpp"

#include <vulkan/vulkan.h>
#include <imgui.h>

#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include <iostream>
#include <vector>

namespace application {
namespace {

constexpr float PI = 3.14159265358979323846f;
constexpr uint32_t MAJOR_STEPS = 64;
constexpr uint32_t MINOR_STEPS = 24;

// A GUI-subsystem executable may hide stderr on Windows. Remember startup
// problems and show them in a dialog instead of silently closing the window.
std::string startup_errors;

std::filesystem::path executableDirectory() {
#ifdef _WIN32
    wchar_t buf[32768]{};
    DWORD count = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (count != 0 && count < std::size(buf))
        return std::filesystem::path(buf).parent_path();
#endif
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    return ec ? std::filesystem::path(".") : cwd;
}

void logStartupError(const std::string& message) {
    startup_errors += message + "\n";
    std::cerr << "Torus Lab 2: " << message << '\n';
    std::ofstream log(executableDirectory() / "torus_lab2_startup.log", std::ios::app);
    if (log) log << message << '\n';
}


struct Vertex {
    float position[3];
    float normal[3];
};

// Matrices are stored in column-major order, as expected by GLSL.
struct Mat4 {
    float m[16]{};
};

struct Vec3 {
    float x, y, z;
};

// std140/std430 layouts: vec4 and mat4 only; no implicit C++ padding.
struct alignas(16) Vec4Data { float x, y, z, w; };

struct alignas(16) SceneUniform {
    Mat4 view_projection;
    Vec4Data camera_position;
    Vec4Data light_direction;
    Vec4Data directional_color; // RGB + intensity
    Vec4Data ambient_color;     // RGB + intensity
    int counts[4];             // point count, spotlight count
};
struct alignas(16) MaterialUniform {
    Mat4 model;
    Vec4Data albedo;
    Vec4Data specular; // RGB + shininess
};
struct alignas(16) PointGPU {
    Vec4Data position_intensity;
    Vec4Data color;
};
struct alignas(16) SpotGPU {
    Vec4Data position_intensity;
    Vec4Data direction_inner; // XYZ ray direction, W cos(inner angle)
    Vec4Data color_outer;     // RGB light color, W cos(outer angle)
};
struct MarkerPush {
    Mat4 mvp;
    Vec4Data color;
};
static_assert(sizeof(SceneUniform) == 144);
static_assert(sizeof(MaterialUniform) == 96);
static_assert(sizeof(PointGPU) == 32);
static_assert(sizeof(SpotGPU) == 48);
static_assert(sizeof(MarkerPush) == 80);

struct PointLight {
    float position[3] = {-1.7f, 0.8f, 1.0f};
    float color[3] = {1.0f, 0.32f, 0.22f};
    float intensity = 5.0f;
};
struct SpotLight {
    float position[3] = {1.5f, 2.1f, 0.7f};
    float direction[3] = {-0.5f, -1.0f, -0.2f};
    float color[3] = {0.45f, 0.65f, 1.0f};
    float intensity = 11.0f;
    float inner_angle = 15.0f;
    float outer_angle = 25.0f;
};
constexpr uint32_t MAX_POINT_LIGHTS = 64;
constexpr uint32_t MAX_SPOT_LIGHTS = 64;
std::vector<PointLight> point_lights = {PointLight{}};
std::vector<SpotLight> spot_lights = {SpotLight{}};

VkBuffer vertex_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = VK_NULL_HANDLE;
VkBuffer index_buffer = VK_NULL_HANDLE;
VmaAllocation index_allocation = VK_NULL_HANDLE;
uint32_t index_count = 0;

VkBuffer marker_vertex_buffer = VK_NULL_HANDLE;
VmaAllocation marker_vertex_allocation = VK_NULL_HANDLE;
VkBuffer marker_index_buffer = VK_NULL_HANDLE;
VmaAllocation marker_index_allocation = VK_NULL_HANDLE;
uint32_t marker_index_count = 0;
VkBuffer cone_vertex_buffer = VK_NULL_HANDLE;
VmaAllocation cone_vertex_allocation = VK_NULL_HANDLE;
uint32_t cone_vertex_count = 0;

VkDescriptorSetLayout scene_set_layout = VK_NULL_HANDLE;
VkDescriptorSetLayout model_set_layout = VK_NULL_HANDLE;
VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
VkDescriptorSet scene_set = VK_NULL_HANDLE;
VkDescriptorSet model_set = VK_NULL_HANDLE;
VkBuffer scene_buffer = VK_NULL_HANDLE;
VmaAllocation scene_allocation = VK_NULL_HANDLE;
VkBuffer model_buffer = VK_NULL_HANDLE;
VmaAllocation model_allocation = VK_NULL_HANDLE;
VkBuffer points_buffer = VK_NULL_HANDLE;
VmaAllocation points_allocation = VK_NULL_HANDLE;
VkBuffer spots_buffer = VK_NULL_HANDLE;
VmaAllocation spots_allocation = VK_NULL_HANDLE;

VkPipelineLayout torus_layout = VK_NULL_HANDLE;
VkPipelineLayout marker_layout = VK_NULL_HANDLE;
VkPipeline torus_pipeline = VK_NULL_HANDLE;
VkPipeline marker_pipeline = VK_NULL_HANDLE;
VkPipeline cone_pipeline = VK_NULL_HANDLE;

float camera_position[3] = {0.0f, 1.8f, 4.3f};
float camera_yaw = -90.0f;
float camera_pitch = -22.72f;
float camera_fov = 45.0f;
float light_direction[3] = {-0.55f, -1.0f, -0.7f};
float light_color[3] = {1.0f, 0.97f, 0.88f};
float light_intensity = 0.85f;
float ambient_color[3] = {0.38f, 0.50f, 0.67f};
float ambient_intensity = 0.16f;
float material_albedo[3] = {0.17f, 0.63f, 0.95f};
float material_specular[3] = {1.0f, 1.0f, 1.0f};
float material_shininess = 48.0f;
bool perspective_projection = true;
float rotation_x = 20.0f, rotation_y = -25.0f, scale = 1.0f;
bool show_light_markers = true;
bool show_spot_cones = true;
float spot_cone_length = 2.1f;

Mat4 identity() {
    Mat4 out{};
    out.m[0] = out.m[5] = out.m[10] = out.m[15] = 1.0f;
    return out;
}

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            for (int k = 0; k < 4; ++k) {
                out.m[col * 4 + row] += a.m[k * 4 + row] * b.m[col * 4 + k];
            }
        }
    }
    return out;
}

Mat4 rotateX(float radians) {
    Mat4 out = identity();
    const float c = std::cos(radians), s = std::sin(radians);
    out.m[5] = c;
    out.m[6] = s;
    out.m[9] = -s;
    out.m[10] = c;
    return out;
}

Mat4 rotateY(float radians) {
    Mat4 out = identity();
    const float c = std::cos(radians), s = std::sin(radians);
    out.m[0] = c;
    out.m[2] = -s;
    out.m[8] = s;
    out.m[10] = c;
    return out;
}

Mat4 uniformScale(float size) {
    Mat4 out = identity();
    out.m[0] = out.m[5] = out.m[10] = size;
    return out;
}

Vec3 subtract(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

float dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3 normalize(Vec3 v) {
    const float inv_len = 1.0f / std::sqrt(dot(v, v));
    return {v.x * inv_len, v.y * inv_len, v.z * inv_len};
}

Mat4 lookAt(Vec3 eye, Vec3 target, Vec3 world_up) {
    const Vec3 forward = normalize(subtract(target, eye));
    const Vec3 right = normalize(cross(forward, world_up));
    const Vec3 up = cross(right, forward);
    Mat4 out = identity();
    out.m[0] = right.x; out.m[4] = right.y; out.m[8] = right.z;
    out.m[1] = up.x; out.m[5] = up.y; out.m[9] = up.z;
    out.m[2] = -forward.x; out.m[6] = -forward.y; out.m[10] = -forward.z;
    out.m[12] = -dot(right, eye);
    out.m[13] = -dot(up, eye);
    out.m[14] = dot(forward, eye);
    return out;
}

// Vulkan NDC: z in [0, 1]; flip Y to keep the object upright.
Mat4 perspective(float fov_y, float aspect, float near_plane, float far_plane) {
    const float f = 1.0f / std::tan(fov_y * 0.5f);
    Mat4 out{};
    out.m[0] = f / aspect;
    out.m[5] = -f;
    out.m[10] = far_plane / (near_plane - far_plane);
    out.m[11] = -1.0f;
    out.m[14] = near_plane * far_plane / (near_plane - far_plane);
    return out;
}

Mat4 orthographic(float half_height, float aspect, float near_plane, float far_plane) {
    Mat4 out = identity();
    out.m[0] = 1.0f / (half_height * aspect);
    out.m[5] = -1.0f / half_height;
    out.m[10] = 1.0f / (near_plane - far_plane);
    out.m[14] = near_plane / (near_plane - far_plane);
    return out;
}

// Parametric torus, 64 * 24 vertices. Normals are analytically derived
// for each vertex: n(u,v) = (cos(v)cos(u), cos(v)sin(u), sin(v)).
void makeTorus(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) {
    constexpr float major_radius = 1.0f;
    constexpr float minor_radius = 0.35f;
    vertices.reserve(MAJOR_STEPS * MINOR_STEPS);
    indices.reserve(MAJOR_STEPS * MINOR_STEPS * 6);

    for (uint32_t i = 0; i < MAJOR_STEPS; ++i) {
        const float u = 2.0f * PI * float(i) / float(MAJOR_STEPS);
        for (uint32_t j = 0; j < MINOR_STEPS; ++j) {
            const float v = 2.0f * PI * float(j) / float(MINOR_STEPS);
            const float cu = std::cos(u), su = std::sin(u);
            const float cv = std::cos(v), sv = std::sin(v);
            const float r = major_radius + minor_radius * cv;
            vertices.push_back({{r * cu, r * su, minor_radius * sv},
                                {cv * cu, cv * su, sv}});
        }
    }

    for (uint32_t i = 0; i < MAJOR_STEPS; ++i) {
        for (uint32_t j = 0; j < MINOR_STEPS; ++j) {
            const uint32_t a = i * MINOR_STEPS + j;
            const uint32_t b = ((i + 1) % MAJOR_STEPS) * MINOR_STEPS + j;
            const uint32_t c = ((i + 1) % MAJOR_STEPS) * MINOR_STEPS + (j + 1) % MINOR_STEPS;
            const uint32_t d = i * MINOR_STEPS + (j + 1) % MINOR_STEPS;
            indices.insert(indices.end(), {a, b, c, a, c, d});
        }
    }
}

bool createBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage,
                  VkBuffer& buffer, VmaAllocation& allocation) {
    auto& ctx = graphics::internal::context;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo alloc_info{};
    alloc_info.usage = VMA_MEMORY_USAGE_AUTO;
    alloc_info.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    alloc_info.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    if (vmaCreateBuffer(ctx.allocator, &info, &alloc_info,
                        &buffer, &allocation, nullptr) != VK_SUCCESS) {
        std::cerr << "Failed to create torus buffer\n";
        return false;
    }
    void* mapped = nullptr;
    if (vmaMapMemory(ctx.allocator, allocation, &mapped) != VK_SUCCESS) {
        std::cerr << "Failed to map torus buffer\n";
        return false;
    }
    std::memcpy(mapped, data, static_cast<size_t>(size));
    const VkResult flush_result = vmaFlushAllocation(ctx.allocator, allocation, 0, size);
    vmaUnmapMemory(ctx.allocator, allocation);
    if (flush_result != VK_SUCCESS) {
        std::cerr << "Failed to flush torus buffer\n";
        return false;
    }
    return true;
}

// Low-poly, unlit bulb meshes (one sphere reused for every light).
void makeSphere(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) {
    constexpr uint32_t rings = 10, slices = 18;
    for (uint32_t r = 0; r <= rings; ++r) {
        const float theta = -PI * 0.5f + PI * float(r) / float(rings);
        for (uint32_t s = 0; s <= slices; ++s) {
            const float phi = 2.0f * PI * float(s) / float(slices);
            const float x = std::cos(theta) * std::cos(phi);
            const float y = std::sin(theta);
            const float z = std::cos(theta) * std::sin(phi);
            vertices.push_back({{x, y, z}, {x, y, z}});
        }
    }
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t s = 0; s < slices; ++s) {
            const uint32_t a = r * (slices + 1) + s;
            const uint32_t b = a + slices + 1;
            indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
}

// Canonical wire cone: apex=(0,0,0), rim radius 1 at local z=-1.
// Vulkan LINE_LIST: two vertices per segment.
void makeConeLines(std::vector<Vertex>& lines) {
    constexpr uint32_t steps = 32;
    auto vertex = [](float x, float y, float z) -> Vertex {
        return {{x, y, z}, {0.0f, 0.0f, 1.0f}};
    };
    for (uint32_t i = 0; i < steps; ++i) {
        const float a = 2.0f * PI * float(i) / float(steps);
        const float b = 2.0f * PI * float(i + 1) / float(steps);
        lines.push_back(vertex(std::cos(a), std::sin(a), -1.0f));
        lines.push_back(vertex(std::cos(b), std::sin(b), -1.0f));
        if (i % 4 == 0) {
            lines.push_back(vertex(0.0f, 0.0f, 0.0f));
            lines.push_back(vertex(std::cos(a), std::sin(a), -1.0f));
        }
    }
}

Mat4 translate(Vec3 pos) {
    Mat4 m = identity();
    m.m[12] = pos.x; m.m[13] = pos.y; m.m[14] = pos.z;
    return m;
}

// Unit cone -Z axis points in the spotlight's ray direction in world space.
Mat4 makeConeModel(const SpotLight& light) {
    Vec3 forward = {light.direction[0], light.direction[1], light.direction[2]};
    if (dot(forward, forward) < 1e-8f) forward = {0.0f, -1.0f, 0.0f};
    forward = normalize(forward);
    const Vec3 reference = std::fabs(forward.y) > 0.98f
        ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const Vec3 right = normalize(cross(forward, reference));
    const Vec3 up = cross(right, forward);
    const float radius = spot_cone_length * std::tan(light.outer_angle * PI / 180.0f);
    Mat4 m = identity();
    m.m[0] = right.x * radius; m.m[1] = right.y * radius; m.m[2] = right.z * radius;
    m.m[4] = up.x * radius;    m.m[5] = up.y * radius;    m.m[6] = up.z * radius;
    m.m[8] = -forward.x * spot_cone_length;
    m.m[9] = -forward.y * spot_cone_length;
    m.m[10] = -forward.z * spot_cone_length;
    m.m[12] = light.position[0]; m.m[13] = light.position[1]; m.m[14] = light.position[2];
    return m;
}

bool uploadBuffer(VmaAllocation allocation, const void* data, VkDeviceSize size) {
    auto& ctx = graphics::internal::context;
    void* mapped = nullptr;
    if (vmaMapMemory(ctx.allocator, allocation, &mapped) != VK_SUCCESS) return false;
    std::memcpy(mapped, data, static_cast<size_t>(size));
    VkResult result = vmaFlushAllocation(ctx.allocator, allocation, 0, size);
    vmaUnmapMemory(ctx.allocator, allocation);
    return result == VK_SUCCESS;
}

bool createDescriptors() {
    auto& ctx = graphics::internal::context;
    const SceneUniform scene{};
    const MaterialUniform model{};
    const std::array<PointGPU, MAX_POINT_LIGHTS> points{};
    const std::array<SpotGPU, MAX_SPOT_LIGHTS> spots{};
    if (!createBuffer(&scene, sizeof(scene), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      scene_buffer, scene_allocation) ||
        !createBuffer(&model, sizeof(model), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      model_buffer, model_allocation) ||
        !createBuffer(points.data(), sizeof(points), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      points_buffer, points_allocation) ||
        !createBuffer(spots.data(), sizeof(spots), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      spots_buffer, spots_allocation)) return false;

    VkDescriptorSetLayoutBinding scene_bindings[3]{};
    scene_bindings[0].binding = 0;
    scene_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    scene_bindings[0].descriptorCount = 1;
    scene_bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    for (uint32_t i = 1; i < 3; ++i) {
        scene_bindings[i].binding = i;
        scene_bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        scene_bindings[i].descriptorCount = 1;
        scene_bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = 3;
    layout_info.pBindings = scene_bindings;
    if (vkCreateDescriptorSetLayout(ctx.device, &layout_info, nullptr, &scene_set_layout) != VK_SUCCESS)
        return false;

    VkDescriptorSetLayoutBinding model_binding{};
    model_binding.binding = 0;
    model_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    model_binding.descriptorCount = 1;
    model_binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    layout_info.bindingCount = 1;
    layout_info.pBindings = &model_binding;
    if (vkCreateDescriptorSetLayout(ctx.device, &layout_info, nullptr, &model_set_layout) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize sizes[2]{};
    sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    sizes[0].descriptorCount = 2;
    sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    sizes[1].descriptorCount = 2;
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = 2;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(ctx.device, &pool_info, nullptr, &descriptor_pool) != VK_SUCCESS)
        return false;

    const VkDescriptorSetLayout layouts[2] = {scene_set_layout, model_set_layout};
    VkDescriptorSet sets[2]{};
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = descriptor_pool;
    alloc.descriptorSetCount = 2;
    alloc.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(ctx.device, &alloc, sets) != VK_SUCCESS) return false;
    scene_set = sets[0];
    model_set = sets[1];

    VkDescriptorBufferInfo buffers[4]{};
    buffers[0] = {scene_buffer, 0, sizeof(SceneUniform)};
    buffers[1] = {points_buffer, 0, sizeof(points)};
    buffers[2] = {spots_buffer, 0, sizeof(spots)};
    buffers[3] = {model_buffer, 0, sizeof(MaterialUniform)};
    VkWriteDescriptorSet writes[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = (i == 3) ? model_set : scene_set;
        writes[i].dstBinding = (i == 3) ? 0 : i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = (i == 1 || i == 2)
            ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[i].pBufferInfo = &buffers[i];
    }
    vkUpdateDescriptorSets(ctx.device, 4, writes, 0, nullptr);
    return true;
}

bool uploadFrameData(const Mat4& view_projection, const Mat4& model) {
    SceneUniform scene{};
    scene.view_projection = view_projection;
    scene.camera_position = {camera_position[0], camera_position[1], camera_position[2], 1.0f};
    scene.light_direction = {light_direction[0], light_direction[1], light_direction[2], 0.0f};
    scene.directional_color = {light_color[0], light_color[1], light_color[2], light_intensity};
    scene.ambient_color = {ambient_color[0], ambient_color[1], ambient_color[2], ambient_intensity};
    scene.counts[0] = static_cast<int>(point_lights.size());
    scene.counts[1] = static_cast<int>(spot_lights.size());
    MaterialUniform material{};
    material.model = model;
    material.albedo = {material_albedo[0], material_albedo[1], material_albedo[2], 1.0f};
    material.specular = {material_specular[0], material_specular[1], material_specular[2], material_shininess};

    std::array<PointGPU, MAX_POINT_LIGHTS> points{};
    for (size_t i = 0; i < point_lights.size(); ++i) {
        const PointLight& p = point_lights[i];
        points[i].position_intensity = {p.position[0], p.position[1], p.position[2], p.intensity};
        points[i].color = {p.color[0], p.color[1], p.color[2], 0.0f};
    }
    std::array<SpotGPU, MAX_SPOT_LIGHTS> spots{};
    for (size_t i = 0; i < spot_lights.size(); ++i) {
        const SpotLight& s = spot_lights[i];
        spots[i].position_intensity = {s.position[0], s.position[1], s.position[2], s.intensity};
        spots[i].direction_inner = {s.direction[0], s.direction[1], s.direction[2],
                                   std::cos(s.inner_angle * PI / 180.0f)};
        spots[i].color_outer = {s.color[0], s.color[1], s.color[2],
                                std::cos(s.outer_angle * PI / 180.0f)};
    }
    return uploadBuffer(scene_allocation, &scene, sizeof(scene)) &&
           uploadBuffer(model_allocation, &material, sizeof(material)) &&
           uploadBuffer(points_allocation, points.data(), sizeof(points)) &&
           uploadBuffer(spots_allocation, spots.data(), sizeof(spots));
}

std::vector<uint32_t> readSpirv(const char* relativePath) {
    // VS Code can run the executable with a working directory other than the
    // project root. Also check relative to its actual location and ancestors.
    const std::filesystem::path shader(relativePath);
    std::vector<std::filesystem::path> candidates{shader};
    std::filesystem::path dir = executableDirectory();
    for (int i = 0; i < 6; ++i) {
        candidates.push_back(dir / shader);
        const auto parent = dir.parent_path();
        if (parent == dir || parent.empty()) break;
        dir = parent;
    }

    for (const auto& candidate : candidates) {
        std::ifstream file(candidate, std::ios::binary | std::ios::ate);
        if (!file) continue;
        const std::streamsize bytes = file.tellg();
        if (bytes <= 0 || bytes % 4 != 0) {
            logStartupError("Invalid SPIR-V file: " + candidate.string());
            return {};
        }
        std::vector<uint32_t> code(static_cast<size_t>(bytes) / sizeof(uint32_t));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.data()), bytes)) {
            logStartupError("Cannot read SPIR-V file: " + candidate.string());
            return {};
        }
        return code;
    }
    logStartupError(std::string("Shader not found: ") + relativePath +
                    ". Build the project to compile all four .spv files.");
    return {};
}

VkShaderModule loadShader(const char* path) {
    auto& ctx = graphics::internal::context;
    const auto code = readSpirv(path);
    if (code.empty()) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = code.size() * sizeof(uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(ctx.device, &info, nullptr, &module) != VK_SUCCESS) {
        logStartupError(std::string("vkCreateShaderModule failed for ") + path);
        return VK_NULL_HANDLE;
    }
    return module;
}

// Shared Vulkan pipeline recipe. Markers do not use descriptor sets or lighting.
bool makePipeline(VkPipelineLayout layout, const char* vs_path, const char* fs_path,
                  VkPrimitiveTopology topology, bool write_depth, VkPipeline& result_pipeline) {
    auto& ctx = graphics::internal::context;
    VkShaderModule vert = loadShader(vs_path);
    VkShaderModule frag = loadShader(fs_path);
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert) vkDestroyShaderModule(ctx.device, vert, nullptr);
        if (frag) vkDestroyShaderModule(ctx.device, frag, nullptr);
        return false;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(Vertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[2]{};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[0].offset = offsetof(Vertex, position);
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[1].offset = offsetof(Vertex, normal);
    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = 1;
    vertex_input.pVertexBindingDescriptions = &binding;
    // Marker vertex shader only reads location 0. Extra location 1 is harmless.
    vertex_input.vertexAttributeDescriptionCount = 2;
    vertex_input.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = topology;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = write_depth ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState color_attachment{};
    color_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &color_attachment;
    VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo pipe{};
    pipe.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe.stageCount = 2;
    pipe.pStages = stages;
    pipe.pVertexInputState = &vertex_input;
    pipe.pInputAssemblyState = &assembly;
    pipe.pViewportState = &viewport;
    pipe.pRasterizationState = &raster;
    pipe.pMultisampleState = &multisampling;
    pipe.pDepthStencilState = &depth;
    pipe.pColorBlendState = &blend;
    pipe.pDynamicState = &dynamic;
    pipe.layout = layout;
    pipe.renderPass = ctx.render_pass;
    pipe.subpass = 0;
    const VkResult status = vkCreateGraphicsPipelines(ctx.device, VK_NULL_HANDLE, 1, &pipe,
                                                        nullptr, &result_pipeline);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (status != VK_SUCCESS) logStartupError(std::string("vkCreateGraphicsPipelines failed for ") + vs_path + " (VkResult " + std::to_string(status) + ")");
    return status == VK_SUCCESS;
}

bool createPipelines() {
    auto& ctx = graphics::internal::context;
    const VkDescriptorSetLayout layouts[2] = {scene_set_layout, model_set_layout};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 2;
    info.pSetLayouts = layouts;
    if (vkCreatePipelineLayout(ctx.device, &info, nullptr, &torus_layout) != VK_SUCCESS)
        return false;

    VkPushConstantRange marker_range{};
    marker_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    marker_range.size = sizeof(MarkerPush); // 80 bytes < Vulkan minimum 128-byte limit
    info.setLayoutCount = 0;
    info.pSetLayouts = nullptr;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &marker_range;
    if (vkCreatePipelineLayout(ctx.device, &info, nullptr, &marker_layout) != VK_SUCCESS)
        return false;

    return makePipeline(torus_layout, "shaders/torus.vert.spv", "shaders/torus.frag.spv",
                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, torus_pipeline) &&
           makePipeline(marker_layout, "shaders/marker.vert.spv", "shaders/marker.frag.spv",
                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, marker_pipeline) &&
           makePipeline(marker_layout, "shaders/marker.vert.spv", "shaders/marker.frag.spv",
                        VK_PRIMITIVE_TOPOLOGY_LINE_LIST, false, cone_pipeline);
}

} // namespace

bool initialize() {
    std::vector<Vertex> torus_vertices, sphere_vertices, cone_lines;
    std::vector<uint32_t> torus_indices, sphere_indices;
    makeTorus(torus_vertices, torus_indices);
    makeSphere(sphere_vertices, sphere_indices);
    makeConeLines(cone_lines);
    index_count = static_cast<uint32_t>(torus_indices.size());
    marker_index_count = static_cast<uint32_t>(sphere_indices.size());
    cone_vertex_count = static_cast<uint32_t>(cone_lines.size());
    startup_errors.clear();
    if (!createBuffer(torus_vertices.data(), torus_vertices.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertex_buffer, vertex_allocation) ||
        !createBuffer(torus_indices.data(), torus_indices.size() * sizeof(uint32_t),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT, index_buffer, index_allocation) ||
        !createBuffer(sphere_vertices.data(), sphere_vertices.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, marker_vertex_buffer, marker_vertex_allocation) ||
        !createBuffer(sphere_indices.data(), sphere_indices.size() * sizeof(uint32_t),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT, marker_index_buffer, marker_index_allocation) ||
        !createBuffer(cone_lines.data(), cone_lines.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, cone_vertex_buffer, cone_vertex_allocation) ||
        !createDescriptors() || !createPipelines()) {
        if (startup_errors.empty()) {
            logStartupError("Initialization failed creating Vulkan buffers, descriptors or pipeline.");
        }
        shutdown();
#ifdef _WIN32
        const std::string message = startup_errors +
            "\nLog file next to the EXE: torus_lab2_startup.log\n"
            "Check that Build succeeded and all 4 shaders/*.spv exist.";
        MessageBoxA(nullptr, message.c_str(), "Torus Lab 2 - startup error", MB_OK | MB_ICONERROR);
#endif
        return false;
    }
    return true;
}

void shutdown() {
    auto& ctx = graphics::internal::context;
    vkQueueWaitIdle(ctx.graphics_queue);
    auto destroy_pipeline = [&](VkPipeline& p) {
        if (p != VK_NULL_HANDLE) { vkDestroyPipeline(ctx.device, p, nullptr); p = VK_NULL_HANDLE; }
    };
    destroy_pipeline(cone_pipeline);
    destroy_pipeline(marker_pipeline);
    destroy_pipeline(torus_pipeline);
    if (marker_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(ctx.device, marker_layout, nullptr); marker_layout = VK_NULL_HANDLE;
    }
    if (torus_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(ctx.device, torus_layout, nullptr); torus_layout = VK_NULL_HANDLE;
    }
    if (descriptor_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(ctx.device, descriptor_pool, nullptr);
        descriptor_pool = VK_NULL_HANDLE; scene_set = VK_NULL_HANDLE; model_set = VK_NULL_HANDLE;
    }
    if (model_set_layout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(ctx.device, model_set_layout, nullptr); model_set_layout = VK_NULL_HANDLE;
    }
    if (scene_set_layout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(ctx.device, scene_set_layout, nullptr); scene_set_layout = VK_NULL_HANDLE;
    }
    auto destroy_buffer = [&](VkBuffer& b, VmaAllocation& a) {
        if (b != VK_NULL_HANDLE) {
            vmaDestroyBuffer(ctx.allocator, b, a); b = VK_NULL_HANDLE; a = VK_NULL_HANDLE;
        }
    };
    destroy_buffer(spots_buffer, spots_allocation);
    destroy_buffer(points_buffer, points_allocation);
    destroy_buffer(model_buffer, model_allocation);
    destroy_buffer(scene_buffer, scene_allocation);
    destroy_buffer(cone_vertex_buffer, cone_vertex_allocation);
    destroy_buffer(marker_index_buffer, marker_index_allocation);
    destroy_buffer(marker_vertex_buffer, marker_vertex_allocation);
    destroy_buffer(index_buffer, index_allocation);
    destroy_buffer(vertex_buffer, vertex_allocation);
}

void update([[maybe_unused]] double time) {
    ImGui::SetNextWindowSize(ImVec2(445.0f, 725.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Lab 2 - Grade 5 | Torus #7");
    ImGui::TextUnformatted("Blinn-Phong: directional + point + spot lights");
    ImGui::Text("Point: %d | Spot: %d", static_cast<int>(point_lights.size()),
                static_cast<int>(spot_lights.size()));
    ImGui::Separator();

    if (ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat3("Position##camera", camera_position, 0.05f, -20.0f, 20.0f, "%.2f");
        ImGui::SliderFloat("Yaw", &camera_yaw, -180.0f, 180.0f, "%.1f deg");
        ImGui::SliderFloat("Pitch", &camera_pitch, -89.0f, 89.0f, "%.1f deg");
        ImGui::SliderFloat("FOV", &camera_fov, 20.0f, 100.0f, "%.1f deg");
        ImGui::Checkbox("Perspective projection", &perspective_projection);
        if (ImGui::Button("Reset camera")) {
            camera_position[0] = 0.0f; camera_position[1] = 1.8f; camera_position[2] = 4.3f;
            camera_yaw = -90.0f; camera_pitch = -22.72f; camera_fov = 45.0f;
        }
    }
    if (ImGui::CollapsingHeader("Directional light", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::SliderFloat3("Ray direction", light_direction, -1.0f, 1.0f, "%.2f");
        ImGui::ColorEdit3("Light color", light_color);
        ImGui::SliderFloat("Intensity##directional", &light_intensity, 0.0f, 5.0f, "%.2f");
    }
    if (ImGui::CollapsingHeader("Ambient light")) {
        ImGui::ColorEdit3("Ambient color", ambient_color);
        ImGui::SliderFloat("Ambient intensity", &ambient_intensity, 0.0f, 2.0f, "%.2f");
    }
    if (ImGui::CollapsingHeader("Torus material")) {
        ImGui::ColorEdit3("Albedo", material_albedo);
        ImGui::ColorEdit3("Specular color", material_specular);
        ImGui::SliderFloat("Shininess", &material_shininess, 2.0f, 256.0f, "%.0f");
    }
    if (ImGui::CollapsingHeader("Torus transform")) {
        ImGui::SliderFloat("Rotate X", &rotation_x, -180.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Rotate Y", &rotation_y, -180.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Scale", &scale, 0.5f, 1.6f, "%.2f");
    }

    if (ImGui::CollapsingHeader("Point lights - storage buffer", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (point_lights.size() < MAX_POINT_LIGHTS && ImGui::Button("Add point light")) {
            PointLight light{};
            light.position[0] += 0.35f * static_cast<float>(point_lights.size());
            point_lights.push_back(light);
        }
        for (size_t i = 0; i < point_lights.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const bool expanded = ImGui::TreeNode("Point light");
            bool remove = false;
            if (expanded) {
                PointLight& p = point_lights[i];
                ImGui::DragFloat3("Position", p.position, 0.03f, -20.0f, 20.0f);
                ImGui::ColorEdit3("Color", p.color);
                ImGui::SliderFloat("Intensity", &p.intensity, 0.0f, 50.0f);
                remove = ImGui::Button("Remove point light");
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (remove) { point_lights.erase(point_lights.begin() + static_cast<std::ptrdiff_t>(i)); break; }
        }
    }

    if (ImGui::CollapsingHeader("Spotlights - storage buffer", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (spot_lights.size() < MAX_SPOT_LIGHTS && ImGui::Button("Add spotlight")) {
            SpotLight light{};
            light.position[0] += 0.25f * static_cast<float>(spot_lights.size());
            spot_lights.push_back(light);
        }
        for (size_t i = 0; i < spot_lights.size(); ++i) {
            ImGui::PushID(static_cast<int>(i) + 1000);
            const bool expanded = ImGui::TreeNode("Spotlight");
            bool remove = false;
            if (expanded) {
                SpotLight& s = spot_lights[i];
                ImGui::DragFloat3("Position", s.position, 0.03f, -20.0f, 20.0f);
                ImGui::SliderFloat3("Ray direction", s.direction, -1.0f, 1.0f);
                ImGui::ColorEdit3("Color", s.color);
                ImGui::SliderFloat("Intensity", &s.intensity, 0.0f, 60.0f);
                ImGui::SliderFloat("Inner angle", &s.inner_angle, 1.0f, 70.0f, "%.0f deg");
                ImGui::SliderFloat("Outer angle", &s.outer_angle, 1.0f, 75.0f, "%.0f deg");
                if (s.outer_angle < s.inner_angle) s.outer_angle = s.inner_angle;
                remove = ImGui::Button("Remove spotlight");
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (remove) { spot_lights.erase(spot_lights.begin() + static_cast<std::ptrdiff_t>(i)); break; }
        }
    }

    if (ImGui::CollapsingHeader("Light visualization", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Show light spheres", &show_light_markers);
        ImGui::Checkbox("Show spot cones", &show_spot_cones);
        ImGui::SliderFloat("Cone length", &spot_cone_length, 0.4f, 5.0f, "%.1f");
        ImGui::TextDisabled("Spheres and cone lines are not lit.");
    }
    ImGui::End();
}

void render(const graphics::internal::FrameData& fd) {
    auto& ctx = graphics::internal::context;
    if (fd.command_buffer == VK_NULL_HANDLE) return;
    const VkCommandBuffer cmd = fd.command_buffer;
    const VkExtent2D extent = ctx.swapchain_extent;
    if (extent.width == 0 || extent.height == 0) return;

    const float aspect = float(extent.width) / float(extent.height);
    const Mat4 model = multiply(rotateY(rotation_y * PI / 180.0f),
                                multiply(rotateX(rotation_x * PI / 180.0f), uniformScale(scale)));
    const Vec3 eye = {camera_position[0], camera_position[1], camera_position[2]};
    const float yaw = camera_yaw * PI / 180.0f;
    const float pitch = camera_pitch * PI / 180.0f;
    const Vec3 forward = normalize({std::cos(yaw) * std::cos(pitch),
                                    std::sin(pitch), std::sin(yaw) * std::cos(pitch)});
    const Vec3 target = {eye.x + forward.x, eye.y + forward.y, eye.z + forward.z};
    const Mat4 view = lookAt(eye, target, {0.0f, 1.0f, 0.0f});
    const Mat4 projection = perspective_projection
        ? perspective(camera_fov * PI / 180.0f, aspect, 0.1f, 100.0f)
        : orthographic(2.15f, aspect, 0.1f, 100.0f);
    const Mat4 vp = multiply(projection, view);

    // The starter waits for the one in-flight frame fence before calling render().
    // Upload the count and both SSBO arrays while the previous submit is finished.
    if (!uploadFrameData(vp, model)) std::cerr << "Could not update scene/light buffers\n";

    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);

    VkClearValue clears[2]{};
    clears[0].color.float32[0] = 0.055f;
    clears[0].color.float32[1] = 0.07f;
    clears[0].color.float32[2] = 0.11f;
    clears[0].color.float32[3] = 1.0f;
    clears[1].depthStencil.depth = 1.0f;
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = ctx.render_pass;
    pass.framebuffer = fd.framebuffer;
    pass.renderArea.extent = extent;
    pass.clearValueCount = 2;
    pass.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    VkRect2D scissor{};
    scissor.extent = extent;
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, torus_pipeline);
    const VkDescriptorSet sets[2] = {scene_set, model_set};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            torus_layout, 0, 2, sets, 0, nullptr);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &offset);
    vkCmdBindIndexBuffer(cmd, index_buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, index_count, 1, 0, 0, 0);

    if (show_light_markers) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, marker_pipeline);
        vkCmdBindVertexBuffers(cmd, 0, 1, &marker_vertex_buffer, &offset);
        vkCmdBindIndexBuffer(cmd, marker_index_buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const PointLight& p : point_lights) {
            const Mat4 m = multiply(translate({p.position[0], p.position[1], p.position[2]}),
                                    uniformScale(0.115f));
            const MarkerPush pc = {multiply(vp, m), {p.color[0], p.color[1], p.color[2], 1.0f}};
            vkCmdPushConstants(cmd, marker_layout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cmd, marker_index_count, 1, 0, 0, 0);
        }
        for (const SpotLight& s : spot_lights) {
            const Mat4 m = multiply(translate({s.position[0], s.position[1], s.position[2]}),
                                    uniformScale(0.135f));
            const MarkerPush pc = {multiply(vp, m), {s.color[0], s.color[1], s.color[2], 1.0f}};
            vkCmdPushConstants(cmd, marker_layout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cmd, marker_index_count, 1, 0, 0, 0);
        }
    }
    if (show_spot_cones) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cone_pipeline);
        vkCmdBindVertexBuffers(cmd, 0, 1, &cone_vertex_buffer, &offset);
        for (const SpotLight& s : spot_lights) {
            const MarkerPush pc = {multiply(vp, makeConeModel(s)), {1.0f, 1.0f, 1.0f, 1.0f}};
            vkCmdPushConstants(cmd, marker_layout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDraw(cmd, cone_vertex_count, 1, 0, 0);
        }
    }
    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);
}

} // namespace application
