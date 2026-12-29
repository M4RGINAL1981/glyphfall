// BloomPass.cpp — see BloomPass.hpp for the chain layout.
#include "render/BloomPass.hpp"

#include "core/Log.hpp"
#include "render/VulkanContext.hpp"

#include <array>
#include <cstring>
#include <initializer_list>

namespace glyphfall::render {

namespace {
constexpr const char* kTag = "BloomPass";
constexpr VkDeviceSize kQuarterDiv = 2; // two halvings => 1/4 linear res

VkFormat chooseFormat(VkPhysicalDevice mem, const std::initializer_list<VkFormat>& wanted,
                      VkImageTiling tiling, VkFormatFeatureFlags features) {
  for (VkFormat f : wanted) {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(mem, f, &props);
    if (tiling == VK_IMAGE_TILING_LINEAR) {
      if ((props.linearTilingFeatures & features) == features) return f;
    } else {
      if ((props.optimalTilingFeatures & features) == features) return f;
    }
  }
  return VK_FORMAT_UNDEFINED;
}
} // namespace

bool BloomPass::initialize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  if (m_pipeline != VK_NULL_HANDLE) {
    GF_LOG_ERROR(kTag, "initialize called twice");
    return false;
  }
  m_ctx = &ctx;
  m_device = ctx.device();
  m_width = width;
  m_height = height;
  m_framesInFlight = std::max(ctx.frameCount(), ctx.swapchainImageCount());
  if (!createTargets(ctx)) return false;
  if (!createResources(ctx)) { destroyTargets(); return false; }
  GF_LOG_INFO(kTag, "initialized: %ux%u quarter-res chain, threshold %.2f",
              m_width, m_height, m_threshold);
  return true;
}

void BloomPass::shutdown() {
  if (m_ctx == nullptr) return;
  destroyResources();
  destroyTargets();
  m_ctx = nullptr;
  m_device = VK_NULL_HANDLE;
}

bool BloomPass::resize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  if (width == m_width && height == m_height) return true;
  vkDeviceWaitIdle(ctx.device());
  destroyResources();
  destroyTargets();
  m_width = width;
  m_height = height;
  if (!createTargets(ctx)) return false;
  if (!createResources(ctx)) { destroyTargets(); return false; }
  return true;
}

bool BloomPass::createTargets(VulkanContext& ctx) {
  const uint32_t w = std::max(1u, m_width / kQuarterDiv);
  const uint32_t h = std::max(1u, m_height / kQuarterDiv);
  VkPhysicalDevice mem = ctx.physicalDevice();
  VkFormat fmt = chooseFormat(mem, {VK_FORMAT_R16G16B16A16_SFLOAT,
                                    VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                                    VK_FORMAT_B8G8R8A8_UNORM},
                              VK_IMAGE_TILING_OPTIMAL,
                              VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
  if (fmt == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "no bloom target format");
    return false;
  }
  auto create = [&](Image& img) -> bool {
    img.format = fmt;
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(ctx.device(), &ici, nullptr, &img.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(ctx.device(), img.image, &req);
    uint32_t mt = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) { vkDestroyImage(ctx.device(), img.image, nullptr); img.image = VK_NULL_HANDLE; return false; }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &img.memory) != VK_SUCCESS ||
        vkBindImageMemory(ctx.device(), img.image, img.memory, 0) != VK_SUCCESS) {
      if (img.memory) vkFreeMemory(ctx.device(), img.memory, nullptr);
      if (img.image) vkDestroyImage(ctx.device(), img.image, nullptr);
      img.memory = VK_NULL_HANDLE; img.image = VK_NULL_HANDLE;
      return false;
    }
    VkImageViewCreateInfo iv{};
    iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    iv.image = img.image;
    iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    iv.format = fmt;
    iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx.device(), &iv, nullptr, &img.view) != VK_SUCCESS) {
      vkFreeMemory(ctx.device(), img.memory, nullptr);
      vkDestroyImage(ctx.device(), img.image, nullptr);
      img.memory = VK_NULL_HANDLE; img.image = VK_NULL_HANDLE;
      return false;
    }
    return true;
  };
  if (!create(m_bright) || !create(m_tmp) || !create(m_bloom)) {
    destroyTargets();
    return false;
  }
  return true;
}

void BloomPass::destroyTargets() {
  if (m_ctx == nullptr) return;
  auto destroy = [&](Image& img) {
    if (img.view != VK_NULL_HANDLE) { vkDestroyImageView(m_ctx->device(), img.view, nullptr); img.view = VK_NULL_HANDLE; }
    if (img.image != VK_NULL_HANDLE) { vkDestroyImage(m_ctx->device(), img.image, nullptr); img.image = VK_NULL_HANDLE; }
    if (img.memory != VK_NULL_HANDLE) { vkFreeMemory(m_ctx->device(), img.memory, nullptr); img.memory = VK_NULL_HANDLE; }
    img.format = VK_FORMAT_UNDEFINED;
  };
  for (auto& fb : m_framebuffers) {
    if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(m_ctx->device(), fb, nullptr);
  }
  m_framebuffers.clear();
  destroy(m_bright);
  destroy(m_tmp);
  destroy(m_bloom);
}

bool BloomPass::createResources(VulkanContext& ctx) {
  // Render pass: single RGBA16F attachment, ends SHADER_READ_ONLY so the
  // ASCII pass can sample it directly.
  VkAttachmentDescription att{};
  att.format = m_bright.format;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  VkAttachmentReference ref{};
  ref.attachment = 0;
  ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;

  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  VkRenderPassCreateInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rp.attachmentCount = 1;
  rp.pAttachments = &att;
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  rp.dependencyCount = 1;
  rp.pDependencies = &dep;
  if (vkCreateRenderPass(ctx.device(), &rp, nullptr, &m_renderPass) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "render pass create failed");
    return false;
  }

  // Framebuffers, one per chain stage target.
  const uint32_t w = std::max(1u, m_width / kQuarterDiv);
  const uint32_t h = std::max(1u, m_height / kQuarterDiv);
  Image* targets[3] = {&m_bright, &m_tmp, &m_bloom};
  m_framebuffers.resize(3);
  for (int i = 0; i < 3; ++i) {
    VkImageView view = targets[i]->view;
    VkFramebufferCreateInfo fb{};
    fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb.renderPass = m_renderPass;
    fb.attachmentCount = 1;
    fb.pAttachments = &view;
    fb.width = w;
    fb.height = h;
    fb.layers = 1;
    if (vkCreateFramebuffer(ctx.device(), &fb, nullptr, &m_framebuffers[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "framebuffer %d create failed", i);
      return false;
    }
  }

  // Descriptor layout: one combined-image sampler (source of the draw).
  VkDescriptorSetLayoutBinding b{};
  b.binding = 0;
  b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  b.descriptorCount = 1;
  b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = 1;
  li.pBindings = &b;
  if (vkCreateDescriptorSetLayout(ctx.device(), &li, nullptr, &m_descriptorLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "descriptor layout create failed");
    return false;
  }

  VkSamplerCreateInfo sc{};
  sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  sc.magFilter = VK_FILTER_LINEAR;
  sc.minFilter = VK_FILTER_LINEAR;
  sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.maxLod = 0.0f;
  if (vkCreateSampler(ctx.device(), &sc, nullptr, &m_sampler) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "sampler create failed");
    return false;
  }

  // Pipeline layout with push constants (mode/texel/threshold).
  VkPushConstantRange pc{};
  pc.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  pc.size = 16; // vec2 texel + float threshold + uint mode
  VkPipelineLayoutCreateInfo pl{};
  pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pl.setLayoutCount = 1;
  pl.pSetLayouts = &m_descriptorLayout;
  pl.pushConstantRangeCount = 1;
  pl.pPushConstantRanges = &pc;
  if (vkCreatePipelineLayout(ctx.device(), &pl, nullptr, &m_pipelineLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "pipeline layout create failed");
    return false;
  }

  // Pipeline: fullscreen triangle (ascii.vert) + bloom.frag.
  const char* spvRoot = GLYPHFALL_SHADERS_ROOT "/spv/";
  VkShaderModule vert = ctx.loadShaderModule(std::string(spvRoot) + "ascii.vert.spv");
  VkShaderModule frag = ctx.loadShaderModule(std::string(spvRoot) + "bloom.frag.spv");
  if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
    GF_LOG_ERROR(kTag, "bloom shaders missing — build shaders first");
    if (vert) vkDestroyShaderModule(ctx.device(), vert, nullptr);
    if (frag) vkDestroyShaderModule(ctx.device(), frag, nullptr);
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

  VkPipelineViewportStateCreateInfo vp{};
  vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dynStates;

  VkPipelineColorBlendAttachmentState ba{};
  ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                    | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  ba.blendEnable = VK_FALSE;
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &ba;

  VkGraphicsPipelineCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pi.stageCount = 2;
  pi.pStages = stages;
  pi.pViewportState = &vp;
  pi.pDynamicState = &dyn;
  pi.pColorBlendState = &cb;
  pi.layout = m_pipelineLayout;
  pi.renderPass = m_renderPass;
  VkResult res = vkCreateGraphicsPipelines(ctx.device(), VK_NULL_HANDLE, 1, &pi, nullptr, &m_pipeline);
  vkDestroyShaderModule(ctx.device(), vert, nullptr);
  vkDestroyShaderModule(ctx.device(), frag, nullptr);
  if (res != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "pipeline create failed (%d)", static_cast<int>(res));
    return false;
  }

  // Descriptor sets: 3 stages per frame in flight.
  m_sets.assign(m_framesInFlight * 3, VK_NULL_HANDLE);
  for (uint32_t i = 0; i < m_framesInFlight; ++i) {
    for (int stage = 0; stage < 3; ++stage) {
      VkDescriptorSetAllocateInfo ai{};
      ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      ai.descriptorPool = ctx.descriptorPool();
      ai.descriptorSetCount = 1;
      ai.pSetLayouts = &m_descriptorLayout;
      if (vkAllocateDescriptorSets(ctx.device(), &ai, &m_sets[i * 3 + stage]) != VK_SUCCESS) {
        GF_LOG_ERROR(kTag, "descriptor set alloc failed");
        return false;
      }
    }
  }
  if (!updateImageDescriptors()) return false;
  return true;
}

void BloomPass::destroyResources() {
  if (m_ctx == nullptr) return;
  if (m_pipeline != VK_NULL_HANDLE) { vkDestroyPipeline(m_ctx->device(), m_pipeline, nullptr); m_pipeline = VK_NULL_HANDLE; }
  if (m_pipelineLayout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(m_ctx->device(), m_pipelineLayout, nullptr); m_pipelineLayout = VK_NULL_HANDLE; }
  if (m_descriptorLayout != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(m_ctx->device(), m_descriptorLayout, nullptr); m_descriptorLayout = VK_NULL_HANDLE; }
  if (m_sampler != VK_NULL_HANDLE) { vkDestroySampler(m_ctx->device(), m_sampler, nullptr); m_sampler = VK_NULL_HANDLE; }
  if (m_renderPass != VK_NULL_HANDLE) { vkDestroyRenderPass(m_ctx->device(), m_renderPass, nullptr); m_renderPass = VK_NULL_HANDLE; }
  m_sets.clear();
}

bool BloomPass::updateImageDescriptors() {
  if (m_srcView == VK_NULL_HANDLE || m_sampler == VK_NULL_HANDLE) return false;
  const Image* srcs[3] = {nullptr, &m_bright, &m_tmp};
  for (uint32_t i = 0; i < m_framesInFlight; ++i) {
    for (int stage = 0; stage < 3; ++stage) {
      VkImageView view = (stage == 0) ? m_srcView : srcs[stage]->view;
      if (view == VK_NULL_HANDLE) continue;
      VkDescriptorImageInfo ii{};
      ii.imageView = view;
      ii.sampler = m_sampler;
      ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      VkWriteDescriptorSet w{};
      w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w.dstSet = m_sets[i * 3 + stage];
      w.dstBinding = 0;
      w.descriptorCount = 1;
      w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w.pImageInfo = &ii;
      vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
  }
  return true;
}

void BloomPass::record(VkCommandBuffer cb, uint32_t frameIndex) {
  if (m_framebuffers.size() < 3 || m_sets.empty()) return;
  if (m_srcDirty) {
    updateImageDescriptors();
    m_srcDirty = false;
  }
  const uint32_t w = std::max(1u, m_width / kQuarterDiv);
  const uint32_t h = std::max(1u, m_height / kQuarterDiv);
  const float texelX = 1.0f / static_cast<float>(w);
  const float texelY = 1.0f / static_cast<float>(h);

  VkClearValue clear{};
  clear.color.float32[3] = 1.0f;

  VkRenderPassBeginInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rp.renderPass = m_renderPass;
  rp.renderArea = {{0, 0}, {w, h}};
  rp.clearValueCount = 1;
  rp.pClearValues = &clear;

  VkViewport viewport{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
  VkRect2D scissor{{0, 0}, {w, h}};

  // Stage draws: [src -> framebuffer]. Stage 0 writes m_bright, stage 1 m_tmp,
  // stage 2 m_bloom; each reads the previous stage's target.
  const int dstStage[3] = {0, 1, 2};
  for (int stage = 0; stage < 3; ++stage) {
    rp.framebuffer = m_framebuffers[dstStage[stage]];
    vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
    vkCmdSetViewport(cb, 0, 1, &viewport);
    vkCmdSetScissor(cb, 0, 1, &scissor);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout,
                            0, 1, &m_sets[frameIndex * 3 + stage], 0, nullptr);
    struct Push { float texelX, texelY, threshold; uint32_t mode; } pc{};
    pc.texelX = texelX;
    pc.texelY = texelY;
    pc.threshold = m_threshold;
    pc.mode = static_cast<uint32_t>(stage); // 0 threshold, 1 hblur, 2 vblur
    vkCmdPushConstants(cb, m_pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(pc), &pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);

    // Sync the just-written target for the next stage's fragment read.
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.image = (stage == 0) ? m_bright.image : (stage == 1) ? m_tmp.image : m_bloom.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cb, &dep);
  }
}

} // namespace glyphfall::render
