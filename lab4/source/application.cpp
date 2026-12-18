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
#include <functional>
#include <limits>
#ifdef _WIN32
#include <objbase.h>
#include <wincodec.h>
#endif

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
    std::cerr << "Torus Lab 4: " << message << '\n';
    std::ofstream log(executableDirectory() / "torus_lab4_startup.log", std::ios::app);
    if (log) log << message << '\n';
}


struct Vertex {
    float position[3];
    float normal[3];
    float uv[2];
};
static_assert(sizeof(Vertex) == 32);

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
    Mat4 light_view_projection;
};
struct alignas(16) MaterialUniform {
    Mat4 model;
    Vec4Data albedo;   // tint RGB
    Vec4Data specular; // tint RGB + shininess
    Vec4Data emissive; // X: emissive strength
};
struct alignas(16) SamplingPush {
    Vec4Data parameters; // time, wave strength, second sample mix, tiling
    int flags[4];       // x = enable nontrivial sampling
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
static_assert(sizeof(SceneUniform) == 208);
static_assert(sizeof(MaterialUniform) == 112);
static_assert(sizeof(SamplingPush) == 32);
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
std::vector<PointLight> point_lights;
std::vector<SpotLight> spot_lights;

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
// Each material owns a descriptor set with the same dynamic model UBO + 3 images.
constexpr uint32_t MATERIAL_COUNT = 4;
constexpr uint32_t MODEL_COUNT = 3;
VkDescriptorSet material_sets[MATERIAL_COUNT]{};
VkDeviceSize model_stride = 0;
struct GPUTexture {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};
struct MaterialTextures {
    GPUTexture albedo, specular, emissive;
};
MaterialTextures textures[MATERIAL_COUNT];
GPUTexture black_fallback;
VkSampler texture_sampler = VK_NULL_HANDLE;
const char* material_names[MATERIAL_COUNT] = {"Matte ceramic", "Lava", "Neon circuit", "Copper"};
int material_selection[MODEL_COUNT] = {3, 1, 0};
constexpr uint32_t SHADOW_SIZE = 2048;
GPUTexture shadow_map;
VkFormat shadow_format = VK_FORMAT_UNDEFINED;
VkSampler shadow_sampler = VK_NULL_HANDLE;
VkPipeline shadow_pipeline = VK_NULL_HANDLE;
VkPipelineLayout shadow_layout = VK_NULL_HANDLE;
bool shadow_ready = false;
bool shadows_enabled = true;
float shadow_extent = 5.5f;
float depth_bias = 1.5f;
float slope_bias = 1.75f;
float torus_height = 0.15f;
bool show_second_torus = false;
bool enable_effect = false;
bool pause_effect = false;
float warp_strength = 0.045f;
float double_sample_mix = 0.4f;
float uv_tiling = 1.0f;
float animation_speed = 1.0f;
float effect_time = 0.0f;
double previous_time = -1.0;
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

float camera_position[3] = {0.0f, 3.5f, 8.5f};
float camera_yaw = -90.0f;
float camera_pitch = -24.0f;
float camera_fov = 45.0f;
float light_direction[3] = {-0.55f, -1.0f, -0.7f};
float light_color[3] = {1.0f, 0.97f, 0.88f};
float light_intensity = 1.1f;
float ambient_color[3] = {0.38f, 0.50f, 0.67f};
float ambient_intensity = 0.16f;
float material_albedo[3] = {1.0f, 1.0f, 1.0f};
float material_emissive_intensity = 1.75f;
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

// Parametric torus, (64+1) * (24+1) vertices. Normals are analytically derived
// for each vertex: n(u,v) = (cos(v)cos(u), cos(v)sin(u), sin(v)).
void makeTorus(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) {
    constexpr float major_radius = 1.0f;
    constexpr float minor_radius = 0.35f;
    vertices.reserve((MAJOR_STEPS + 1) * (MINOR_STEPS + 1));
    indices.reserve(MAJOR_STEPS * MINOR_STEPS * 6);

    for (uint32_t i = 0; i <= MAJOR_STEPS; ++i) {
        const float u = 2.0f * PI * float(i) / float(MAJOR_STEPS);
        for (uint32_t j = 0; j <= MINOR_STEPS; ++j) {
            const float v = 2.0f * PI * float(j) / float(MINOR_STEPS);
            const float cu = std::cos(u), su = std::sin(u);
            const float cv = std::cos(v), sv = std::sin(v);
            const float r = major_radius + minor_radius * cv;
            vertices.push_back({{r * cu, r * su, minor_radius * sv},
                                {cv * cu, cv * su, sv},
                                {float(i) / float(MAJOR_STEPS), float(j) / float(MINOR_STEPS)}});
        }
    }

    for (uint32_t i = 0; i < MAJOR_STEPS; ++i) {
        for (uint32_t j = 0; j < MINOR_STEPS; ++j) {
            const uint32_t stride = MINOR_STEPS + 1;
            const uint32_t a = i * stride + j;
            const uint32_t b = (i + 1) * stride + j;
            const uint32_t c = (i + 1) * stride + (j + 1);
            const uint32_t d = i * stride + (j + 1);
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
        vmaDestroyBuffer(ctx.allocator, buffer, allocation);
        buffer = VK_NULL_HANDLE; allocation = VK_NULL_HANDLE;
        return false;
    }
    std::memcpy(mapped, data, static_cast<size_t>(size));
    const VkResult flush_result = vmaFlushAllocation(ctx.allocator, allocation, 0, size);
    vmaUnmapMemory(ctx.allocator, allocation);
    if (flush_result != VK_SUCCESS) {
        std::cerr << "Failed to flush torus buffer\n";
        vmaDestroyBuffer(ctx.allocator, buffer, allocation);
        buffer = VK_NULL_HANDLE; allocation = VK_NULL_HANDLE;
        return false;
    }
    return true;
}


// Transfer once during initialization. A transient command buffer on the graphics
// queue is sufficient because the starter exposes graphics_queue_index but no upload pool.
bool submitUpload(const std::function<void(VkCommandBuffer)>& record) {
    auto& ctx = graphics::internal::context;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = ctx.graphics_queue_index;
    if (vkCreateCommandPool(ctx.device, &pool_info, nullptr, &pool) != VK_SUCCESS) return false;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    const bool allocated = vkAllocateCommandBuffers(ctx.device, &ai, &cmd) == VK_SUCCESS;
    bool ok = false;
    if (allocated) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS) {
            record(cmd);
            if (vkEndCommandBuffer(cmd) == VK_SUCCESS) {
                VkSubmitInfo si{};
                si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                si.commandBufferCount = 1;
                si.pCommandBuffers = &cmd;
                if (vkQueueSubmit(ctx.graphics_queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS)
                    ok = vkQueueWaitIdle(ctx.graphics_queue) == VK_SUCCESS;
            }
        }
    }
    vkDestroyCommandPool(ctx.device, pool, nullptr);
    return ok;
}

bool createDeviceLocalBuffer(const void* bytes, VkDeviceSize size, VkBufferUsageFlags usage,
                             VkBuffer& buffer, VmaAllocation& allocation) {
    auto& ctx = graphics::internal::context;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = VK_NULL_HANDLE;
    if (!createBuffer(bytes, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, staging_allocation))
        return false;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    ai.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bool ok = vmaCreateBuffer(ctx.allocator, &bi, &ai, &buffer, &allocation, nullptr) == VK_SUCCESS;
    if (ok) ok = submitUpload([&](VkCommandBuffer cmd) {
        VkBufferCopy region{};
        region.size = size;
        vkCmdCopyBuffer(cmd, staging, buffer, 1, &region);
        VkBufferMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = buffer;
        barrier.offset = 0;
        barrier.size = size;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                             0, 0, nullptr, 1, &barrier, 0, nullptr);
    });
    vmaDestroyBuffer(ctx.allocator, staging, staging_allocation);
    if (!ok) logStartupError("Cannot upload GPU-local geometry buffer");
    return ok;
}

// Windows Imaging Component is the system image-decoding library (PNG/JPEG/BMP).
// Files are really loaded from textures/, not generated in the shader or hardcoded.
std::filesystem::path locateFile(const std::string& relative) {
    const std::filesystem::path r(relative);
    if (std::filesystem::exists(r)) return r;
    std::filesystem::path root = executableDirectory();
    for (int i = 0; i < 7; ++i) {
        const auto found = root / r;
        if (std::filesystem::exists(found)) return found;
        const auto parent = root.parent_path();
        if (parent == root || parent.empty()) break;
        root = parent;
    }
    return {};
}

bool decodeImage(const std::filesystem::path& file, std::vector<uint8_t>& rgba,
                 uint32_t& width, uint32_t& height) {
#ifdef _WIN32
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool must_uninit = SUCCEEDED(init);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return false;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IWICImagingFactory, reinterpret_cast<void**>(&factory)))) break;
        if (FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                        WICDecodeMetadataCacheOnLoad, &decoder))) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 8192 || h > 8192) break;
        if (FAILED(factory->CreateFormatConverter(&converter))) break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;
        width = static_cast<uint32_t>(w);
        height = static_cast<uint32_t>(h);
        rgba.resize(size_t(width) * height * 4);
        ok = SUCCEEDED(converter->CopyPixels(nullptr, width * 4,
                                             static_cast<UINT>(rgba.size()), rgba.data()));
    } while (false);
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (must_uninit) CoUninitialize();
    if (!ok) logStartupError("Could not decode image: " + file.string());
    return ok;
#else
    (void)file; (void)rgba; (void)width; (void)height;
    logStartupError("This Windows version uses WIC to decode textures");
    return false;
#endif
}

bool uploadTexturePixels(const std::vector<uint8_t>& rgba, uint32_t width,
                         uint32_t height, GPUTexture& texture) {
    auto& ctx = graphics::internal::context;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = VK_NULL_HANDLE;
    if (!createBuffer(rgba.data(), rgba.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      staging, staging_allocation)) return false;
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.extent = {width, height, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    ai.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bool ok = vmaCreateImage(ctx.allocator, &ii, &ai,
                             &texture.image, &texture.allocation, nullptr) == VK_SUCCESS;
    if (ok) ok = submitUpload([&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = texture.image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {width, height, 1};
        vkCmdCopyBufferToImage(cmd, staging, texture.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    });
    vmaDestroyBuffer(ctx.allocator, staging, staging_allocation);
    if (!ok) return false;
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = texture.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (vkCreateImageView(ctx.device, &vi, nullptr, &texture.view) != VK_SUCCESS) return false;
    return true;
}

bool loadTexture(const std::string& name, GPUTexture& t) {
    const auto path = locateFile("textures/" + name);
    if (path.empty()) { logStartupError("Texture not found: textures/" + name); return false; }
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    return decodeImage(path, rgba, width, height) && uploadTexturePixels(rgba, width, height, t);
}

bool createTextureResources() {
    auto& ctx = graphics::internal::context;
    // The black 1-pixel fallback is used for maps missing specular or emissive channels.
    if (!uploadTexturePixels({0, 0, 0, 255}, 1, 1, black_fallback)) return false;
    static const char* names[MATERIAL_COUNT][3] = {
        {"ceramic_albedo.png", nullptr, nullptr},
        {"lava_albedo.png", "lava_specular.png", "lava_emissive.png"},
        {"circuit_albedo.png", "circuit_specular.png", "circuit_emissive.png"},
        {"copper_albedo.png", "copper_specular.png", nullptr}
    };
    for (uint32_t i = 0; i < MATERIAL_COUNT; ++i) {
        if (!loadTexture(names[i][0], textures[i].albedo)) return false;
        if (names[i][1] && !loadTexture(names[i][1], textures[i].specular)) return false;
        if (names[i][2] && !loadTexture(names[i][2], textures[i].emissive)) return false;
    }
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.maxLod = 0.0f;
    return vkCreateSampler(ctx.device, &si, nullptr, &texture_sampler) == VK_SUCCESS;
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

// Создаём отдельную текстуру глубины и sampler со сравнением.
bool createShadowResources() {
    auto& ctx = graphics::internal::context;
    for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM}) {
        VkFormatProperties3 props3{};
        props3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
        VkFormatProperties2 props2{};
        props2.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
        props2.pNext = &props3;
        vkGetPhysicalDeviceFormatProperties2(ctx.physical_device, f, &props2);
        const VkFormatFeatureFlags2 required = VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
        if ((props3.optimalTilingFeatures & required) == required) { shadow_format = f; break; }
    }
    if (shadow_format == VK_FORMAT_UNDEFINED) { logStartupError("No sampled depth format"); return false; }
    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = shadow_format;
    image.extent = {SHADOW_SIZE, SHADOW_SIZE, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx.allocator, &image, &alloc, &shadow_map.image, &shadow_map.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = shadow_map.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = shadow_format;
    view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx.device, &view, nullptr, &shadow_map.view) != VK_SUCCESS) return false;
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    sampler.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    sampler.compareEnable = VK_TRUE;
    sampler.compareOp = VK_COMPARE_OP_LESS;
    sampler.maxLod = 0.0f;
    return vkCreateSampler(ctx.device, &sampler, nullptr, &shadow_sampler) == VK_SUCCESS;
}

bool createDescriptors() {
    auto& ctx = graphics::internal::context;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(ctx.physical_device, &props);
    const VkDeviceSize align = std::max<VkDeviceSize>(
        1, props.limits.minUniformBufferOffsetAlignment);
    model_stride = ((sizeof(MaterialUniform) + align - 1) / align) * align;
    if (model_stride > UINT32_MAX) return false;
    const SceneUniform scene{};
    const std::array<PointGPU, MAX_POINT_LIGHTS> points{};
    const std::array<SpotGPU, MAX_SPOT_LIGHTS> spots{};
    std::vector<uint8_t> model_memory(static_cast<size_t>(model_stride * MODEL_COUNT), 0);
    if (!createBuffer(&scene, sizeof(scene), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      scene_buffer, scene_allocation) ||
        !createBuffer(model_memory.data(), model_memory.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      model_buffer, model_allocation) ||
        !createBuffer(points.data(), sizeof(points), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      points_buffer, points_allocation) ||
        !createBuffer(spots.data(), sizeof(spots), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      spots_buffer, spots_allocation)) return false;

    VkDescriptorSetLayoutBinding scene_bindings[4]{};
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
    scene_bindings[3].binding = 3;
    scene_bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    scene_bindings[3].descriptorCount = 1;
    scene_bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 4;
    li.pBindings = scene_bindings;
    if (vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &scene_set_layout) != VK_SUCCESS)
        return false;

    VkDescriptorSetLayoutBinding model_bindings[4]{};
    model_bindings[0].binding = 0;
    model_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    model_bindings[0].descriptorCount = 1;
    model_bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    for (uint32_t i = 1; i <= 3; ++i) {
        model_bindings[i].binding = i;
        model_bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        model_bindings[i].descriptorCount = 1;
        model_bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    li.bindingCount = 4;
    li.pBindings = model_bindings;
    if (vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &model_set_layout) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize sizes[4]{};
    sizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    sizes[1] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, MATERIAL_COUNT};
    sizes[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    sizes[3] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MATERIAL_COUNT * 3 + 1};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = 1 + MATERIAL_COUNT;
    pi.poolSizeCount = 4;
    pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(ctx.device, &pi, nullptr, &descriptor_pool) != VK_SUCCESS)
        return false;

    VkDescriptorSetAllocateInfo da{};
    da.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    da.descriptorPool = descriptor_pool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &scene_set_layout;
    if (vkAllocateDescriptorSets(ctx.device, &da, &scene_set) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, MATERIAL_COUNT> model_layouts{};
    model_layouts.fill(model_set_layout);
    da.descriptorSetCount = MATERIAL_COUNT;
    da.pSetLayouts = model_layouts.data();
    if (vkAllocateDescriptorSets(ctx.device, &da, material_sets) != VK_SUCCESS) return false;

    VkDescriptorBufferInfo scene_info[3] = {
        {scene_buffer, 0, sizeof(SceneUniform)},
        {points_buffer, 0, sizeof(points)},
        {spots_buffer, 0, sizeof(spots)}
    };
    VkWriteDescriptorSet sw[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        sw[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        sw[i].dstSet = scene_set;
        sw[i].dstBinding = i;
        sw[i].descriptorCount = 1;
        sw[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                 : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        sw[i].pBufferInfo = &scene_info[i];
    }
    vkUpdateDescriptorSets(ctx.device, 3, sw, 0, nullptr);
    VkDescriptorImageInfo shadow_info{shadow_sampler, shadow_map.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet shadow_write{};
    shadow_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    shadow_write.dstSet = scene_set;
    shadow_write.dstBinding = 3;
    shadow_write.descriptorCount = 1;
    shadow_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    shadow_write.pImageInfo = &shadow_info;
    vkUpdateDescriptorSets(ctx.device, 1, &shadow_write, 0, nullptr);

    const VkDescriptorBufferInfo dynamic_info = {model_buffer, 0, sizeof(MaterialUniform)};
    for (uint32_t i = 0; i < MATERIAL_COUNT; ++i) {
        VkDescriptorImageInfo images[3]{};
        GPUTexture* maps[3] = {
            &textures[i].albedo,
            textures[i].specular.view ? &textures[i].specular : &black_fallback,
            textures[i].emissive.view ? &textures[i].emissive : &black_fallback
        };
        for (uint32_t j = 0; j < 3; ++j) {
            images[j].sampler = texture_sampler;
            images[j].imageView = maps[j]->view;
            images[j].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        VkWriteDescriptorSet mw[4]{};
        for (uint32_t j = 0; j < 4; ++j) {
            mw[j].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            mw[j].dstSet = material_sets[i];
            mw[j].dstBinding = j;
            mw[j].descriptorCount = 1;
            mw[j].descriptorType = j == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                          : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            if (j == 0) mw[j].pBufferInfo = &dynamic_info;
            else mw[j].pImageInfo = &images[j - 1];
        }
        vkUpdateDescriptorSets(ctx.device, 4, mw, 0, nullptr);
    }
    return true;
}

bool uploadFrameData(const Mat4& view_projection, const Mat4 (&models)[MODEL_COUNT], const Mat4& light_vp) {
    SceneUniform scene{};
    scene.view_projection = view_projection;
    scene.light_view_projection = light_vp;
    scene.counts[2] = shadows_enabled ? 1 : 0;
    scene.camera_position = {camera_position[0], camera_position[1], camera_position[2], 1.0f};
    scene.light_direction = {light_direction[0], light_direction[1], light_direction[2], 0.0f};
    scene.directional_color = {light_color[0], light_color[1], light_color[2], light_intensity};
    scene.ambient_color = {ambient_color[0], ambient_color[1], ambient_color[2], ambient_intensity};
    scene.counts[0] = static_cast<int>(point_lights.size());
    scene.counts[1] = static_cast<int>(spot_lights.size());
    std::vector<uint8_t> dynamic_models(static_cast<size_t>(model_stride * MODEL_COUNT), 0);
    for (uint32_t i = 0; i < MODEL_COUNT; ++i) {
        MaterialUniform material{};
        material.model = models[i];
        material.albedo = {material_albedo[0], material_albedo[1], material_albedo[2], 1.0f};
        material.specular = {material_specular[0], material_specular[1], material_specular[2], material_shininess};
        material.emissive = {material_emissive_intensity, 0.0f, 0.0f, 0.0f};
        if (i == 2) {
            material.albedo = {0.85f, 0.85f, 0.85f, 1.0f};
            material.specular = {0.0f, 0.0f, 0.0f, 32.0f};
            material.emissive = {0.0f, 0.0f, 0.0f, 0.0f};
        }
        std::memcpy(dynamic_models.data() + i * static_cast<size_t>(model_stride),
                    &material, sizeof(material));
    }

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
           uploadBuffer(model_allocation, dynamic_models.data(), dynamic_models.size()) &&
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
    const bool depth_only = fs_path == nullptr;
    VkShaderModule frag = depth_only ? VK_NULL_HANDLE : loadShader(fs_path);
    if (vert == VK_NULL_HANDLE || (!depth_only && frag == VK_NULL_HANDLE)) {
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
    VkVertexInputAttributeDescription attrs[3]{};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[0].offset = offsetof(Vertex, position);
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[1].offset = offsetof(Vertex, normal);
    attrs[2].location = 2;
    attrs[2].binding = 0;
    attrs[2].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[2].offset = offsetof(Vertex, uv);
    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = 1;
    vertex_input.pVertexBindingDescriptions = &binding;
    // Marker vertex shader reads only location 0; additional attributes are ignored.
    vertex_input.vertexAttributeDescriptionCount = depth_only ? 1 : 3;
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
    raster.depthBiasEnable = depth_only ? VK_TRUE : VK_FALSE;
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
    blend.attachmentCount = depth_only ? 0 : 1;
    blend.pAttachments = depth_only ? nullptr : &color_attachment;
    VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = depth_only ? 3 : 2;
    dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo pipe{};
    pipe.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe.stageCount = depth_only ? 1 : 2;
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
    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.depthAttachmentFormat = shadow_format;
    pipe.pNext = depth_only ? &rendering : nullptr;
    pipe.renderPass = depth_only ? VK_NULL_HANDLE : ctx.render_pass;
    pipe.subpass = 0;
    const VkResult status = vkCreateGraphicsPipelines(ctx.device, VK_NULL_HANDLE, 1, &pipe,
                                                        nullptr, &result_pipeline);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    if (frag) vkDestroyShaderModule(ctx.device, frag, nullptr);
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
    VkPushConstantRange sampling_range{};
    sampling_range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    sampling_range.size = sizeof(SamplingPush);
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &sampling_range;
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

    VkPushConstantRange shadow_range{};
    shadow_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    shadow_range.size = sizeof(Mat4);
    info.pPushConstantRanges = &shadow_range;
    if (vkCreatePipelineLayout(ctx.device, &info, nullptr, &shadow_layout) != VK_SUCCESS) return false;
    if (!makePipeline(shadow_layout, "shaders/shadow.vert.spv", nullptr,
                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, shadow_pipeline)) return false;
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
    // Пол: четыре вершины, два треугольника, в общих GPU-буферах.
    const uint32_t base = static_cast<uint32_t>(torus_vertices.size());
    torus_vertices.insert(torus_vertices.end(), {
        {{-4.5f, -1.5f, -4.5f}, {0,1,0}, {0,0}},
        {{-4.5f, -1.5f,  4.5f}, {0,1,0}, {0,4}},
        {{ 4.5f, -1.5f,  4.5f}, {0,1,0}, {4,4}},
        {{ 4.5f, -1.5f, -4.5f}, {0,1,0}, {4,0}}
    });
    torus_indices.insert(torus_indices.end(), {base, base+1, base+2, base, base+2, base+3});
    marker_index_count = static_cast<uint32_t>(sphere_indices.size());
    cone_vertex_count = static_cast<uint32_t>(cone_lines.size());
    startup_errors.clear();
    if (!createDeviceLocalBuffer(torus_vertices.data(), torus_vertices.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertex_buffer, vertex_allocation) ||
        !createDeviceLocalBuffer(torus_indices.data(), torus_indices.size() * sizeof(uint32_t),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT, index_buffer, index_allocation) ||
        !createDeviceLocalBuffer(sphere_vertices.data(), sphere_vertices.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, marker_vertex_buffer, marker_vertex_allocation) ||
        !createDeviceLocalBuffer(sphere_indices.data(), sphere_indices.size() * sizeof(uint32_t),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT, marker_index_buffer, marker_index_allocation) ||
        !createDeviceLocalBuffer(cone_lines.data(), cone_lines.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, cone_vertex_buffer, cone_vertex_allocation) ||
        !createTextureResources() || !createShadowResources() || !createDescriptors() || !createPipelines()) {
        if (startup_errors.empty()) {
            logStartupError("Initialization failed creating Vulkan buffers, descriptors or pipeline.");
        }
        shutdown();
#ifdef _WIN32
        const std::string message = startup_errors +
            "\nLog file next to the EXE: torus_lab4_startup.log\n"
            "Check Build, shaders/*.spv and textures/*.png in project root.";
        MessageBoxA(nullptr, message.c_str(), "Torus Lab 4 - startup error", MB_OK | MB_ICONERROR);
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
    destroy_pipeline(shadow_pipeline);
    if (shadow_layout) { vkDestroyPipelineLayout(ctx.device, shadow_layout, nullptr); shadow_layout = VK_NULL_HANDLE; }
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
        descriptor_pool = VK_NULL_HANDLE; scene_set = VK_NULL_HANDLE;
        for (auto& set : material_sets) set = VK_NULL_HANDLE;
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
    if (texture_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(ctx.device, texture_sampler, nullptr);
        texture_sampler = VK_NULL_HANDLE;
    }
    auto destroy_texture = [&](GPUTexture& tex) {
        if (tex.view) vkDestroyImageView(ctx.device, tex.view, nullptr);
        if (tex.image) vmaDestroyImage(ctx.allocator, tex.image, tex.allocation);
        tex = {};
    };
    for (auto& t : textures) {
        destroy_texture(t.albedo);
        destroy_texture(t.specular);
        destroy_texture(t.emissive);
    }
    destroy_texture(black_fallback);
    if (shadow_sampler) { vkDestroySampler(ctx.device, shadow_sampler, nullptr); shadow_sampler = VK_NULL_HANDLE; }
    destroy_texture(shadow_map);
    shadow_ready = false;
}

void update(double time) {
    if (previous_time >= 0.0 && !pause_effect)
        effect_time += static_cast<float>(std::clamp(time - previous_time, 0.0, 0.1) * animation_speed);
    previous_time = time;
    ImGui::SetNextWindowSize(ImVec2(460.0f, 740.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Lab 4 - Shadow mapping | Torus #7");
    ImGui::TextUnformatted("Directional shadows | Dynamic Rendering");
    ImGui::Text("Point: %d | Spot: %d", static_cast<int>(point_lights.size()),
                static_cast<int>(spot_lights.size()));
    ImGui::Separator();
    if (ImGui::CollapsingHeader("Shadow mapping", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Enable shadows", &shadows_enabled);
        ImGui::SliderFloat("Orthographic half-size", &shadow_extent, 1.0f, 12.0f);
        ImGui::Text("Projection area: %.1f x %.1f", 2 * shadow_extent, 2 * shadow_extent);
        ImGui::SliderFloat("Depth bias", &depth_bias, 0.0f, 15.0f);
        ImGui::SliderFloat("Slope bias", &slope_bias, 0.0f, 5.0f);
        ImGui::SliderFloat("Torus height", &torus_height, -0.1f, 2.0f);
        if (ImGui::Button("Reset shadows")) { shadow_extent = 5.5f; depth_bias = 1.5f; slope_bias = 1.75f; shadows_enabled = true; torus_height = 0.15f; }
    }

    if (ImGui::CollapsingHeader("Camera")) {
        ImGui::DragFloat3("Position##camera", camera_position, 0.05f, -20.0f, 20.0f, "%.2f");
        ImGui::SliderFloat("Yaw", &camera_yaw, -180.0f, 180.0f, "%.1f deg");
        ImGui::SliderFloat("Pitch", &camera_pitch, -89.0f, 89.0f, "%.1f deg");
        ImGui::SliderFloat("FOV", &camera_fov, 20.0f, 100.0f, "%.1f deg");
        ImGui::Checkbox("Perspective projection", &perspective_projection);
        if (ImGui::Button("Reset camera")) {
            camera_position[0] = 0.0f; camera_position[1] = 3.5f; camera_position[2] = 8.5f;
            camera_yaw = -90.0f; camera_pitch = -24.0f; camera_fov = 45.0f;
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
        ImGui::SliderFloat("Emissive strength", &material_emissive_intensity, 0.0f, 5.0f);
    }
    if (ImGui::CollapsingHeader("Torus transform")) {
        ImGui::SliderFloat("Rotate X", &rotation_x, -180.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Rotate Y", &rotation_y, -180.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Scale", &scale, 0.5f, 1.6f, "%.2f");
    }

    if (ImGui::CollapsingHeader("Textures")) {
        ImGui::Combo("Left torus material", &material_selection[0], material_names, MATERIAL_COUNT);
        ImGui::Checkbox("Show second torus", &show_second_torus);
        ImGui::Combo("Right torus material", &material_selection[1], material_names, MATERIAL_COUNT);
        ImGui::TextDisabled("Each material has its own descriptor set / 3 textures.");
        ImGui::TextDisabled("Missing emissive map -> black 1x1 fallback.");
    }
    if (ImGui::CollapsingHeader("Animated texture sampling")) {
        ImGui::Checkbox("Enable animated effect on left torus", &enable_effect);
        ImGui::Checkbox("Pause animation", &pause_effect);
        ImGui::SliderFloat("Speed", &animation_speed, 0.0f, 4.0f);
        ImGui::SliderFloat("Warp strength", &warp_strength, 0.0f, 0.22f);
        ImGui::SliderFloat("Second UV sample mix", &double_sample_mix, 0.0f, 1.0f);
        ImGui::SliderFloat("UV tiling", &uv_tiling, 0.5f, 8.0f);
        ImGui::TextDisabled("Effect switches through fragment push constants.");
    }

    if (ImGui::CollapsingHeader("Point lights - storage buffer")) {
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

    if (ImGui::CollapsingHeader("Spotlights - storage buffer")) {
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
    const Mat4 model_rotation = multiply(rotateY(rotation_y * PI / 180.0f),
                                multiply(rotateX(rotation_x * PI / 180.0f), uniformScale(scale * 0.83f)));
    const Mat4 models[MODEL_COUNT] = {
        multiply(translate({show_second_torus ? -1.55f : 0.0f, torus_height, 0.0f}), model_rotation),
        multiply(translate({1.55f, torus_height, 0.0f}), model_rotation),
        identity()
    };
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
    Vec3 ray{light_direction[0], light_direction[1], light_direction[2]};
    if (dot(ray, ray) < 0.000001f) ray = {0, -1, 0};
    ray = normalize(ray);
    const Vec3 center{0, -0.5f, 0};
    const Vec3 sun_eye{center.x - 12 * ray.x, center.y - 12 * ray.y, center.z - 12 * ray.z};
    const Vec3 up = std::abs(ray.y) > 0.98f ? Vec3{0,0,1} : Vec3{0,1,0};
    const Mat4 light_vp = multiply(orthographic(shadow_extent, 1.0f, 0.1f, 30.0f), lookAt(sun_eye, center, up));
    if (!uploadFrameData(vp, models, light_vp)) std::cerr << "Could not update scene/light buffers\n";

    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);

    // Проход 1: рисуем глубину со стороны солнца без RenderPass/Framebuffer.
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = shadow_ready ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = shadow_ready ? VK_ACCESS_SHADER_READ_BIT : 0;
    barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = shadow_map.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, shadow_ready ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkRenderingAttachmentInfo depth_attachment{};
    depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth_attachment.imageView = shadow_map.view;
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth_attachment.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea.extent = {SHADOW_SIZE, SHADOW_SIZE};
    rendering.layerCount = 1;
    rendering.pDepthAttachment = &depth_attachment;
    vkCmdBeginRendering(cmd, &rendering);
    VkViewport shadow_viewport{0, 0, float(SHADOW_SIZE), float(SHADOW_SIZE), 0, 1};
    VkRect2D shadow_scissor{{0,0}, {SHADOW_SIZE, SHADOW_SIZE}};
    vkCmdSetViewport(cmd, 0, 1, &shadow_viewport);
    vkCmdSetScissor(cmd, 0, 1, &shadow_scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_pipeline);
    vkCmdSetDepthBias(cmd, depth_bias, 0.0f, slope_bias);
    VkDeviceSize shadow_offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &shadow_offset);
    vkCmdBindIndexBuffer(cmd, index_buffer, 0, VK_INDEX_TYPE_UINT32);
    for (uint32_t i = 0; i < MODEL_COUNT; ++i) {
        if (i == 1 && !show_second_torus) continue;
        const Mat4 mvp = multiply(light_vp, models[i]);
        vkCmdPushConstants(cmd, shadow_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(mvp), &mvp);
        vkCmdDrawIndexed(cmd, i == 2 ? 6 : index_count, 1, i == 2 ? index_count : 0, 0, 0);
    }
    vkCmdEndRendering(cmd);
    // После записи глубины переводим изображение в режим чтения шейдером.
    barrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    shadow_ready = true;

    // Проход 2: обычная отрисовка со стороны камеры.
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
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &offset);
    vkCmdBindIndexBuffer(cmd, index_buffer, 0, VK_INDEX_TYPE_UINT32);
    for (uint32_t i = 0; i < MODEL_COUNT; ++i) {
        if (i == 1 && !show_second_torus) continue;
        const uint32_t dynamic_offset = static_cast<uint32_t>(model_stride * i);
        const VkDescriptorSet sets[2] = {scene_set, material_sets[material_selection[i]]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                torus_layout, 0, 2, sets, 1, &dynamic_offset);
        SamplingPush sampling{};
        sampling.parameters = {effect_time, warp_strength, double_sample_mix, i == 2 ? 1.0f : uv_tiling};
        sampling.flags[0] = i == 0 && enable_effect ? 1 : 0;
        vkCmdPushConstants(cmd, torus_layout, VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(sampling), &sampling);
        vkCmdDrawIndexed(cmd, i == 2 ? 6 : index_count, 1, i == 2 ? index_count : 0, 0, 0);
    }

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
