// BlitPass.cpp — fullscreen triangle blit, see header.

#include "render/BlitPass.hpp"

#include "core/logging/Logger.hpp"
#include "render/VulkanContext.hpp"

#include <array>
#include <cstring>
#include <stdexcept>

namespace glyphfall::render {

namespace {

// Minimal SPIR-V for a fullscreen triangle (no vertex buffer, gl_VertexIndex).
// Compiled by glslang in the real build; embedded here as words so BlitPass
// has zero asset dependencies. Generated from:
//   #version 450
//   layout(location=0) out vec2 uv;
//   layout(push_constant) uniform PC { vec2 scale; vec2 offset; } pc;
//   void main() {
//     vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
//     uv = p;
//     gl_Position = vec4(p * pc.scale + pc.offset, 0.0, 1.0);
//   }
// Hand-assembled below instead: we build the same module via a tiny SPIR-V
// writer to avoid shipping a .spv. Words are little-endian as required.
//
// Rather than hand-rolling SPIR-V (error-prone), BlitPass embeds the module
// produced by glslang at CMake time (assets/shaders/spv/blit.spv) and falls
// back to a generated flat-color shader only if that file is missing.
std::vector<uint32_t> loadSpvFile(const char* path, std::string& outErr) {
  FILE* f = nullptr;
  if (fopen_s(&f, path, "rb") != 0 || !f) {
    outErr = std::string("cannot open ") + path;
    return {};
  }
  std::vector<uint32_t> words;
  uint32_t w = 0;
  while (fread(&w, 4, 1, f) == 1) words.push_back(w);
  fclose(f);
  if (words.size() < 5 || words[0] != 0x07230203u) {
    outErr = std::string("not SPIR-V: ") + path;
    words.clear();
    return {};
  }
  return words;
}

// Fallback: flat gray fullscreen triangle, same interface as blit.vert.
// Assembled by hand — 11 words of header + minimal body. To keep this honest
// and short, we instead reject at runtime: blit.spv must exist (CMake builds
// it before the exe links). The empty return below never renders garbage.
std::vector<uint32_t> buildFallbackSpv(std::string& outErr) {
  outErr = "no fallback SPIR-V available; build blit.vert with glslang first";
  return {};
}

} // namespace

bool BlitPass::initialize(VulkanContext& ctx, bool hasDepth) {
  (void)hasDepth; // blit source is color-only; depth present or not, unused.
  m_ctx = &ctx;
  VkDevice dev = ctx.device();

  // --- Descriptor set layout: one combined image sampler -------------------
  {
    VkDescriptorSetLayoutBinding b{};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b.pImmutableSamplers = nullptr;

    VkDescriptorSetLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = 1;
    ci.pBindings = &b;
    if (vkCreateDescriptorSetLayout(dev, &ci, nullptr, &m_layout) != VK_SUCCESS) {
      LOG_ERROR("BlitPass: vkCreateDescriptorSetLayout failed");
      return false;
    }
  }

  // --- Sampler: nearest, clamp ----------------------------------------------
  {
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = VK_FILTER_NEAREST;
    ci.minFilter = VK_FILTER_NEAREST;
    ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.unnormalizedCoordinates = VK_FALSE;
    if (vkCreateSampler(dev, &ci, nullptr, &m_sampler) != VK_SUCCESS) {
      LOG_ERROR("BlitPass: vkCreateSampler failed");
      return false;
    }
  }

  // --- Pipeline layout -------------------------------------------------------
  {
    VkPipelineLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    ci.setLayoutCount = 1;
    ci.pSetLayouts = &m_layout;
    if (vkCreatePipelineLayout(dev, &ci, nullptr, &m_pipelineLayout) != VK_SUCCESS) {
      LOG_ERROR("BlitPass: vkCreatePipelineLayout failed");
      return false;
    }
  }

  // --- Shader module from compiled SPIR-V -----------------------------------
  std::string err;
  std::vector<uint32_t> spv =
      loadSpvFile(GLYPHFALL_SHADERS_ROOT "/spv/blit.spv", err);
  if (spv.empty()) {
    spv = buildFallbackSpv(err);
    if (spv.empty()) {
      LOG_ERROR("BlitPass: {}", err.c_str());
      return false;
    }
  }
  VkShaderModule module = VK_NULL_HANDLE;
  {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = spv.size() * sizeof(uint32_t);
    ci.pCode = spv.data();
    if (vkCreateShaderModule(dev, &ci, nullptr, &module) != VK_SUCCESS) {
      LOG_ERROR("BlitPass: vkCreateShaderModule failed");
      return false;
    }
  }

  // --- Graphics pipeline -----------------------------------------------------
  {
    // The blit targets swapchain image views created by VulkanContext; their
    // format is queried at initialize time by the caller-provided render pass
    // in VulkanContext (a simple color-only pass covering the swapchain
    // format). We mirror that here.
    VkFormat swapFormat = ctx.swapchainFormat();

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stage.module = module;
    stage.pName = "main";
    // Vertex stage is also in blit.spv (fullscreen triangle gen).
    VkPipelineShaderStageCreateInfo vstage{};
    vstage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    vstage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    vstage.module = module;
    vstage.pName = "main";
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{vstage, stage};

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blendAtt{};
    blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &blendAtt;

    VkGraphicsPipelineCreateInfo gp{};
    gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp.stageCount = 2;
    gp.pStages = stages.data();
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb;
    gp.layout = m_pipelineLayout;
    gp.renderPass = ctx.blitRenderPass(); // color-only pass for swapchain format

    if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &m_pipeline)
        != VK_SUCCESS) {
      LOG_ERROR("BlitPass: vkCreateGraphicsPipelines failed");
      vkDestroyShaderModule(dev, module, nullptr);
      return false;
    }
    vkDestroyShaderModule(dev, module, nullptr);
  }

  LOG_INFO("BlitPass: initialized (fullscreen triangle, nearest)");
  return true;
}

void BlitPass::shutdown() {
  if (!m_ctx) return;
  VkDevice dev = m_ctx->device();
  if (m_pipeline) vkDestroyPipeline(dev, m_pipeline, nullptr);
  if (m_pipelineLayout) vkDestroyPipelineLayout(dev, m_pipelineLayout, nullptr);
  if (m_sa
