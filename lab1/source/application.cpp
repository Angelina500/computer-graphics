#include "application.hpp"

#include <vulkan/vulkan.h>
#include <imgui.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

namespace application {
namespace {

constexpr float PI = 3.14159265358979323846f;
constexpr uint32_t MAJOR_STEPS = 64;
constexpr uint32_t MINOR_STEPS = 24;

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

struct PushConstants {
    Mat4 mvp;
    Mat4 model;
};
static_assert(sizeof(PushConstants) == 128);

VkBuffer vertex_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = VK_NULL_HANDLE;
VkBuffer index_buffer = VK_NULL_HANDLE;
VmaAllocation index_allocation = VK_NULL_HANDLE;
VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
VkPipeline pipeline = VK_NULL_HANDLE;
uint32_t index_count = 0;

bool perspective_projection = true;
float rotation_x = 20.0f;
float rotation_y = -25.0f;
float scale = 1.0f;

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

// Parametric torus, 64 * 24 vertices. The hole is preserved on both sides.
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

std::vector<uint32_t> readSpirv(const char* path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::cerr << "Shader not found: " << path << " (run from project root)\n";
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        std::cerr << "Invalid SPIR-V shader: " << path << '\n';
        return {};
    }
    std::vector<uint32_t> code(static_cast<size_t>(size) / sizeof(uint32_t));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(code.data()), size)) {
        std::cerr << "Cannot read SPIR-V shader: " << path << '\n';
        return {};
    }
    return code;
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
        std::cerr << "Failed to create shader module: " << path << '\n';
    }
    return module;
}

bool createPipeline() {
    auto& ctx = graphics::internal::context;

    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push_range.offset = 0;
    push_range.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push_range;
    if (vkCreatePipelineLayout(ctx.device, &layout_info, nullptr, &pipeline_layout) != VK_SUCCESS) {
        std::cerr << "Failed to create torus pipeline layout\n";
        return false;
    }

    VkShaderModule vert = loadShader("shaders/torus.vert.spv");
    VkShaderModule frag = loadShader("shaders/torus.frag.spv");
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device, vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device, frag, nullptr);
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
    vertex_input.vertexAttributeDescriptionCount = 2;
    vertex_input.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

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
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendAttachmentState color_attachment{};
    color_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo color_blend{};
    color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &color_attachment;

    VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisampling;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &color_blend;
    info.pDynamicState = &dynamic;
    info.layout = pipeline_layout;
    info.renderPass = ctx.render_pass;
    info.subpass = 0;

    const VkResult result = vkCreateGraphicsPipelines(ctx.device, VK_NULL_HANDLE, 1,
                                                       &info, nullptr, &pipeline);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (result != VK_SUCCESS) {
        std::cerr << "Failed to create torus graphics pipeline\n";
        return false;
    }
    return true;
}

} // namespace

bool initialize() {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    makeTorus(vertices, indices);
    index_count = static_cast<uint32_t>(indices.size());

    if (!createBuffer(vertices.data(), vertices.size() * sizeof(Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertex_buffer, vertex_allocation) ||
        !createBuffer(indices.data(), indices.size() * sizeof(uint32_t),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT, index_buffer, index_allocation) ||
        !createPipeline()) {
        shutdown(); // Clean up partially created resources on failure.
        return false;
    }
    return true;
}

void shutdown() {
    auto& ctx = graphics::internal::context;
    vkQueueWaitIdle(ctx.graphics_queue);
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(ctx.device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    if (pipeline_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(ctx.device, pipeline_layout, nullptr);
        pipeline_layout = VK_NULL_HANDLE;
    }
    if (index_buffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(ctx.allocator, index_buffer, index_allocation);
        index_buffer = VK_NULL_HANDLE;
        index_allocation = VK_NULL_HANDLE;
    }
    if (vertex_buffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(ctx.allocator, vertex_buffer, vertex_allocation);
        vertex_buffer = VK_NULL_HANDLE;
        vertex_allocation = VK_NULL_HANDLE;
    }
}

void update([[maybe_unused]] double time) {
    ImGui::Begin("Lab 1 - Torus (variant 7)");
    ImGui::Text("Basic task: 3D torus");
    ImGui::Checkbox("Perspective projection", &perspective_projection);
    ImGui::SliderFloat("Rotate X", &rotation_x, -180.0f, 180.0f, "%.0f deg");
    ImGui::SliderFloat("Rotate Y", &rotation_y, -180.0f, 180.0f, "%.0f deg");
    ImGui::SliderFloat("Scale", &scale, 0.5f, 1.6f, "%.2f");
    ImGui::End();
}

void render(const graphics::internal::FrameData& fd) {
    auto& ctx = graphics::internal::context;
    if (fd.command_buffer == VK_NULL_HANDLE) return;
    const VkCommandBuffer cmd = fd.command_buffer;
    const VkExtent2D extent = ctx.swapchain_extent;

    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin_info);

    VkClearValue clears[2]{};
    clears[0].color.float32[0] = 0.075f;
    clears[0].color.float32[1] = 0.09f;
    clears[0].color.float32[2] = 0.13f;
    clears[0].color.float32[3] = 1.0f;
    clears[1].depthStencil.depth = 1.0f;
    clears[1].depthStencil.stencil = 0;

    VkRenderPassBeginInfo pass_info{};
    pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass_info.renderPass = ctx.render_pass;
    pass_info.framebuffer = fd.framebuffer;
    pass_info.renderArea.offset = {0, 0};
    pass_info.renderArea.extent = extent;
    pass_info.clearValueCount = 2;
    pass_info.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &pass_info, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.extent = extent;
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    const float aspect = static_cast<float>(extent.width) /
                         static_cast<float>(extent.height ? extent.height : 1);
    const Mat4 model = multiply(rotateY(rotation_y * PI / 180.0f),
                                multiply(rotateX(rotation_x * PI / 180.0f),
                                         uniformScale(scale)));
    const Mat4 view = lookAt({0.0f, 1.8f, 4.3f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    const Mat4 projection = perspective_projection
        ? perspective(45.0f * PI / 180.0f, aspect, 0.1f, 20.0f)
        : orthographic(2.15f, aspect, 0.1f, 20.0f);
    const PushConstants pc = {multiply(projection, multiply(view, model)), model};

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(pc), &pc);
    const VkDeviceSize vertex_offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &vertex_offset);
    vkCmdBindIndexBuffer(cmd, index_buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, index_count, 1, 0, 0, 0);

    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);
}

} // namespace application
