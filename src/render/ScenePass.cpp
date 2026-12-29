// ScenePass.cpp — HDR offscreen geometry pass for the low-poly world.
//
// Renders every loaded chunk mesh (and dynamic entities) into two offscreen
// targets that the material-aware ASCII pass consumes later:
//   attachment 0: HDR color   (RGBA16F)
//   attachment 1: material id (RGBA8, rgb = packed normal, a = material)
// plus a D32_SFLOAT depth buffer. The pass also provides a provisional blit
// to the swapchain so the smoke test shows something before the ASCII pass
// lands; that blit is replaced (not extended) by the ASCII pass.

#include "render/ScenePass.hpp"

#include "core/logging/Logger.hpp"
#include "render/VulkanContext.hpp"

#include <array>
#include <cstring>

namespace glyphfall::render {

namespace {

constexpr const char* kTag = "ScenePass";

// Interleaved vertex layout shared with scene.vert (36 bytes).
//   loc 0: position  vec3 (R32G32B32_SFLOAT)
//   loc 1: normal    vec3 (R32G32B32_SFLOAT)
//   loc 2: uv        vec2 (R32G32_SFLOAT)
//   loc 3: material  float (R32_SFLOAT)
constexpr VkDeviceSize kVertexStride = 36;

VkFormat chooseFormat(VkPhysicalDevice mem,
                      const std::vector<VkFormat>& candidates,
                      VkImageTiling tiling,
                      VkFormatFeatureFlags features) {
  for (VkFormat f : candidates) {
    VkFormatProperties props{};
    if (tiling == VK_IMAGE_TILING_LINEAR) {
      vkGetPhysicalDeviceFormatProperties(mem, f, &props);
      if ((props.linearTilingFeatures & features) == features) return f;
    } else {
      vkGetPhysicalDeviceFormatProperties(mem, f, &props);
      if ((props.optimalTilingFeatures & features) == features) return f;
    }
  }
  return VK_FORMAT_UNDEFINED;
}

} // namespace

bool ScenePass::initialize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  if (m_pipeline != VK_NULL_HANDLE) {
    GF_LOG_ERROR(kTag, "ScenePass::initialize called twice");
    return false;
  }
  m_ctx = &ctx;
  m_device = ctx.device();
  m_width = width;
  m_height = height;
  // Per-image resources: main.cpp indexes UBOs/descriptor sets by the swapchain
  // image index, which can exceed frameCount (Vulkan may return minImageCount+1).
  m_framesInFlight = std::max(ctx.frameCount(), ctx.swapchainImageCount());

  GF_LOG_INFO(kTag, "init: creating offscreen targets");
  if (!createOffscreenTargets(ctx)) return false;
  GF_LOG_INFO(kTag, "init: creating render pass");
  if (!createRenderPass(ctx)) { destroyOffscreenTargets(ctx); return false; }
  if (!createReflectionFramebuffer(ctx)) { destroyOffscreenTargets(ctx); return false; }
  GF_LOG_INFO(kTag, "init: creating descriptor layout");
  if (!createDescriptorLayout(ctx)) { destroyOffscreenTargets(ctx); return false; }
  GF_LOG_INFO(kTag, "init: creating uniform buffers");
  if (!createUniformBuffers(ctx)) {
    destroyOffscreenTargets(ctx);
    vkDestroyDescriptorSetLayout(m_device, m_descriptorLayout, nullptr);
    m_descriptorLayout = VK_NULL_HANDLE;
    return false;
  }
  GF_LOG_INFO(kTag, "init: creating scene pipeline");
  if (!createPipeline(ctx)) {
    destroyUniformBuffers();
    destroyOffscreenTargets(ctx);
    vkDestroyDescriptorSetLayout(m_device, m_descriptorLayout, nullptr);
    m_descriptorLayout = VK_NULL_HANDLE;
    return false;
  }
  GF_LOG_INFO(kTag, "init: creating blit resources");
  if (!createBlitResources(ctx)) {
    destroyBlitResources();
    if (m_pipeline != VK_NULL_HANDLE) {
      vkDestroyPipeline(m_device, m_pipeline, nullptr);
      m_pipeline = VK_NULL_HANDLE;
    }
    if (m_pipelineLayout != VK_NULL_HANDLE) {
      vkDestroyPipelineLayout(m_device, m_pipelineLayout, nullptr);
      m_pipelineLayout = VK_NULL_HANDLE;
    }
    destroyUniformBuffers();
    destroyOffscreenTargets(ctx);
    vkDestroyDescriptorSetLayout(m_device, m_descriptorLayout, nullptr);
    m_descriptorLayout = VK_NULL_HANDLE;
    return false;
  }

  GF_LOG_INFO(kTag, "ScenePass initialized: %dx%d HDR + material targets, %d frames in flight",
           width, height, m_framesInFlight);
  return true;
}

void ScenePass::shutdown() {
  if (m_ctx == nullptr) return;
  VkDevice device = m_device;

  destroyGeometryBuffers();
  destroyReflectionGeometry();

  if (m_stagingBuffer != VK_NULL_HANDLE) {
    vkDestroyBuffer(device, m_stagingBuffer, nullptr);
    m_stagingBuffer = VK_NULL_HANDLE;
  }
  if (m_stagingMemory != VK_NULL_HANDLE) {
    vkFreeMemory(device, m_stagingMemory, nullptr);
    m_stagingMemory = VK_NULL_HANDLE;
    m_stagingMapped = nullptr;
    m_stagingCapacity = 0;
  }

  destroyUniformBuffers();
  destroyBlitResources();

  if (m_framebuffer != VK_NULL_HANDLE) {
    vkDestroyFramebuffer(device, m_framebuffer, nullptr);
    m_framebuffer = VK_NULL_HANDLE;
  }
  if (m_renderPass != VK_NULL_HANDLE) {
    vkDestroyRenderPass(device, m_renderPass, nullptr);
    m_renderPass = VK_NULL_HANDLE;
  }
  destroyOffscreenTargets(*m_ctx);

  if (m_pipeline != VK_NULL_HANDLE) {
    vkDestroyPipeline(device, m_pipeline, nullptr);
    m_pipeline = VK_NULL_HANDLE;
  }
  if (m_pipelineLayout != VK_NULL_HANDLE) {
    vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
    m_pipelineLayout = VK_NULL_HANDLE;
  }
  if (m_descriptorLayout != VK_NULL_HANDLE) {
    vkDestroyDescriptorSetLayout(device, m_descriptorLayout, nullptr);
    m_descriptorLayout = VK_NULL_HANDLE;
  }

  m_staticVerts.clear();
  m_staticIndices.clear();
  m_staticDraws.clear();
  m_dynamicVerts.clear();
  m_dynamicIndices.clear();
  m_dynamicDraws.clear();

  m_ctx = nullptr;
  m_device = VK_NULL_HANDLE;
  GF_LOG_INFO(kTag, "ScenePass shut down");
}

bool ScenePass::resize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  if (width == m_width && height == m_height) return true;
  GF_LOG_INFO(kTag, "ScenePass resize: %dx%d -> %dx%d", m_width, m_height, width, height);

  // Wait for anything still using the old targets before tearing them down.
  vkDeviceWaitIdle(ctx.device());

  if (m_framebuffer != VK_NULL_HANDLE) {
    vkDestroyFramebuffer(ctx.device(), m_framebuffer, nullptr);
    m_framebuffer = VK_NULL_HANDLE;
  }
  destroyOffscreenTargets(ctx);

  m_width = width;
  m_height = height;
  if (!createOffscreenTargets(ctx)) return false;
  if (!createReflectionFramebuffer(ctx)) return false;
  if (!updateReflectionDescriptors()) return false;

  // Recreate the framebuffer against the new render pass targets.
  std::array<VkImageView, 3> attachments = {
      m_hdrColor.view, m_matInfo.view, m_depth.view};
  VkFramebufferCreateInfo fb{};
  fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fb.renderPass = m_renderPass;
  fb.attachmentCount = 3;
  fb.pAttachments = attachments.data();
  fb.width = m_width;
  fb.height = m_height;
  fb.layers = 1;
  if (vkCreateFramebuffer(ctx.device(), &fb, nullptr, &m_framebuffer) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateFramebuffer failed after resize");
    return false;
  }

  // Offscreen views were recreated: repoint blit descriptors at the new
  // HDR view, otherwise they sample freed image views after a resize.
  if (!m_blitDescriptorSets.empty()) {
    std::vector<VkDescriptorImageInfo> infos(m_blitDescriptorSets.size());
    std::vector<VkWriteDescriptorSet> writes(m_blitDescriptorSets.size());
    for (size_t i = 0; i < m_blitDescriptorSets.size(); ++i) {
      infos[i] = {};
      infos[i].imageView = m_hdrColor.view;
      infos[i].sampler = m_blitSampler;
      infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      writes[i] = {};
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = m_blitDescriptorSets[i];
      writes[i].dstBinding = 0;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(ctx.device(), static_cast<uint32_t>(writes.size()),
                           writes.data(), 0, nullptr);
  }
  return true;
}

// ---------------------------------------------------------------------------
// Offscreen targets
// ---------------------------------------------------------------------------

bool ScenePass::createOffscreenTargets(VulkanContext& ctx) {
  VkPhysicalDevice mem = ctx.physicalDevice();

  // HDR color: must be color-renderable; RGBA16F is the standard HDR target.
  m_hdrColor.format = chooseFormat(mem, {
      VK_FORMAT_R16G16B16A16_SFLOAT,
      VK_FORMAT_B10G11R11_UFLOAT_PACK32,
      VK_FORMAT_R16G16B16A16_UNORM,
      VK_FORMAT_B8G8R8A8_SRGB},
      VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
  if (m_hdrColor.format == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "No suitable HDR color format found");
    return false;
  }

  // Material id: plain RGBA8 color attachment.
  m_matInfo.format = chooseFormat(mem, {VK_FORMAT_R8G8B8A8_UNORM},
                                  VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
  if (m_matInfo.format == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "No suitable material-info format found");
    return false;
  }

  // Depth: D32_SFLOAT preferred, D24_UNORM_S8UInt fallback.
  m_depth.format = chooseFormat(mem, {
      VK_FORMAT_D32_SFLOAT,
      VK_FORMAT_D24_UNORM_S8_UINT},
      VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
  if (m_depth.format == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "No suitable depth format found");
    return false;
  }

  auto createImage = [&](VkFormat fmt, VkImageUsageFlags usage,
                         VkImageAspectFlags aspect,
                         VkImage& image, VkImageView& view,
                         VkDeviceMemory& memory) -> bool {
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {m_width, m_height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(ctx.device(), &ici, nullptr, &image) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateImage failed (%d)", static_cast<int>(fmt));
      return false;
    }

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(ctx.device(), image, &req);
    VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, props);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No device-local memory for offscreen image");
      vkDestroyImage(ctx.device(), image, nullptr);
      image = VK_NULL_HANDLE;
      return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &memory) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateMemory failed for offscreen image");
      vkDestroyImage(ctx.device(), image, nullptr);
      image = VK_NULL_HANDLE;
      return false;
    }
    if (vkBindImageMemory(ctx.device(), image, memory, 0) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkBindImageMemory failed for offscreen image");
      vkFreeMemory(ctx.device(), memory, nullptr);
      vkDestroyImage(ctx.device(), image, nullptr);
      image = VK_NULL_HANDLE;
      memory = VK_NULL_HANDLE;
      return false;
    }

    VkImageViewCreateInfo iv{};
    iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    iv.image = image;
    iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    iv.format = fmt;
    iv.subresourceRange = {aspect, 0, 1, 0, 1};
    if (vkCreateImageView(ctx.device(), &iv, nullptr, &view) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateImageView failed for offscreen image");
      vkFreeMemory(ctx.device(), memory, nullptr);
      vkDestroyImage(ctx.device(), image, nullptr);
      image = VK_NULL_HANDLE;
      memory = VK_NULL_HANDLE;
      return false;
    }
    return true;
  };

  if (!createImage(m_hdrColor.format,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                   | VK_IMAGE_USAGE_SAMPLED_BIT,
                   VK_IMAGE_ASPECT_COLOR_BIT,
                   m_hdrColor.image, m_hdrColor.view, m_hdrColor.memory)) {
    return false;
  }
  if (!createImage(m_matInfo.format,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                   | VK_IMAGE_USAGE_SAMPLED_BIT,
                   VK_IMAGE_ASPECT_COLOR_BIT,
                   m_matInfo.image, m_matInfo.view, m_matInfo.memory)) {
    destroyOffscreenTargets(ctx);
    return false;
  }
  if (!createImage(m_depth.format,
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                   VK_IMAGE_ASPECT_DEPTH_BIT,
                   m_depth.image, m_depth.view, m_depth.memory)) {
    destroyOffscreenTargets(ctx);
    return false;
  }

  // Half-res planar reflection targets for the water shader.
  if (!createReflectionTargets(ctx)) {
    destroyOffscreenTargets(ctx);
    return false;
  }

  // Framebuffer over the fresh targets.
  std::array<VkImageView, 3> attachments = {
      m_hdrColor.view, m_matInfo.view, m_depth.view};
  VkFramebufferCreateInfo fb{};
  fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fb.renderPass = m_renderPass;
  fb.attachmentCount = 3;
  fb.pAttachments = attachments.data();
  fb.width = m_width;
  fb.height = m_height;
  fb.layers = 1;
  if (vkCreateFramebuffer(ctx.device(), &fb, nullptr, &m_framebuffer) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateFramebuffer failed");
    return false;
  }
  return true;
}

void ScenePass::destroyOffscreenTargets(VulkanContext& ctx) {
  auto destroy = [&](OffscreenImage& img) {
    if (img.view != VK_NULL_HANDLE) {
      vkDestroyImageView(ctx.device(), img.view, nullptr);
      img.view = VK_NULL_HANDLE;
    }
    if (img.image != VK_NULL_HANDLE) {
      vkDestroyImage(ctx.device(), img.image, nullptr);
      img.image = VK_NULL_HANDLE;
    }
    if (img.memory != VK_NULL_HANDLE) {
      vkFreeMemory(ctx.device(), img.memory, nullptr);
      img.memory = VK_NULL_HANDLE;
    }
    img.format = VK_FORMAT_UNDEFINED;
  };
  destroy(m_hdrColor);
  destroy(m_matInfo);
  destroy(m_depth);
  destroyReflectionTargets();
}

// ---------------------------------------------------------------------------
// Render pass / pipeline / descriptors
// ---------------------------------------------------------------------------

bool ScenePass::createRenderPass(VulkanContext& ctx) {
  // Color attachments: HDR color + material id. Depth attachment: D32.
  std::array<VkAttachmentDescription, 3> colors{};
  for (auto& c : colors) {
    c.samples = VK_SAMPLE_COUNT_1_BIT;
    c.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    c.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    c.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    c.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  colors[0].format = m_hdrColor.format;
  colors[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  colors[1].format = m_matInfo.format;
  colors[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  colors[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;

  VkAttachmentDescription depth{};
  depth.format = m_depth.format;
  depth.samples = VK_SAMPLE_COUNT_1_BIT;
  depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  std::array<VkAttachmentReference, 4> refs{};
  refs[0] = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  refs[1] = {1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  refs[2] = {2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  refs[3] = {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED};

  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 2;
  sub.pColorAttachments = refs.data();
  sub.pDepthStencilAttachment = &refs[2];

  // Resolve dependencies before the next subpass / present.
  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
  dep.srcAccessMask = 0;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                      | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

  // Attachments: [0]=HDR color, [1]=material info, [2]=depth. The old code
  // passed colors.data() (3 entries, third one left format-UNDEFINED) and never
  // used the properly-configured `depth` description: an invalid render pass
  // with a depth attachment of undefined format -> depth test silently broken
  // (objects showed through each other) and undefined driver behaviour.
  std::array<VkAttachmentDescription, 3> allAtts{};
  allAtts[0] = colors[0];
  allAtts[1] = colors[1];
  allAtts[2] = depth;

  VkRenderPassCreateInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rp.attachmentCount = 3;
  rp.pAttachments = allAtts.data();
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  rp.dependencyCount = 1;
  rp.pDependencies = &dep;

  if (vkCreateRenderPass(ctx.device(), &rp, nullptr, &m_renderPass) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateRenderPass failed");
    return false;
  }
  return true;
}

bool ScenePass::createDescriptorLayout(VulkanContext& ctx) {
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

  VkDescriptorSetLayoutBinding samplerBinding{};
  samplerBinding.binding = 1;
  samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  samplerBinding.descriptorCount = 1;
  samplerBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

  VkDescriptorSetLayoutBinding bindings[2] = {binding, samplerBinding};
  VkDescriptorSetLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = 2;
  li.pBindings = bindings;
  if (vkCreateDescriptorSetLayout(ctx.device(), &li, nullptr, &m_descriptorLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateDescriptorSetLayout failed");
    return false;
  }
  return true;
}

bool ScenePass::createUniformBuffers(VulkanContext& ctx) {
  VkDeviceSize size = sizeof(SceneUBO);
  m_uboBuffers.resize(m_framesInFlight);
  m_uboMemories.resize(m_framesInFlight);
  m_uboMapped.resize(m_framesInFlight);
  m_descriptorSets.resize(m_framesInFlight);

  VkBufferCreateInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bi.size = size;
  bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

  VkMemoryRequirements req{};
  VkDescriptorSetLayout setLayout = m_descriptorLayout;

  // Sampler for the water shader's planar-reflection lookups.
  {
    VkSamplerCreateInfo sc{};
    sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sc.magFilter = VK_FILTER_LINEAR;
    sc.minFilter = VK_FILTER_LINEAR;
    sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = 0.0f;
    if (vkCreateSampler(ctx.device(), &sc, nullptr, &m_reflSampler) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "reflection sampler create failed");
      return false;
    }
  }

  m_reflUboBuffers.resize(m_framesInFlight);
  m_reflUboMemories.resize(m_framesInFlight);
  m_reflUboMapped.resize(m_framesInFlight);
  m_reflDescriptorSets.resize(m_framesInFlight);

  for (uint32_t i = 0; i < m_framesInFlight; ++i) {
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_uboBuffers[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateBuffer failed for scene UBO");
      return false;
    }
    vkGetBufferMemoryRequirements(ctx.device(), m_uboBuffers[i], &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                          | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No host-visible memory for scene UBO");
      return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &m_uboMemories[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateMemory failed for scene UBO");
      return false;
    }
    if (vkBindBufferMemory(ctx.device(), m_uboBuffers[i], m_uboMemories[i], 0) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkBindBufferMemory failed for scene UBO");
      return false;
    }
    if (vkMapMemory(ctx.device(), m_uboMemories[i], 0, size, 0, &m_uboMapped[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkMapMemory failed for scene UBO");
      return false;
    }
    std::memset(m_uboMapped[i], 0, size);

    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = ctx.descriptorPool();
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout;
    if (vkAllocateDescriptorSets(ctx.device(), &ai, &m_descriptorSets[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateDescriptorSets failed for scene");
      return false;
    }
    VkDescriptorBufferInfo dbi{m_uboBuffers[i], 0, size};
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = m_descriptorSets[i];
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);

    // Mirror UBO + mirror descriptor set (same layout; the water shader
    // samples the reflection target through binding 1 in BOTH sets).
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_reflUboBuffers[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateBuffer failed for mirror UBO");
      return false;
    }
    vkGetBufferMemoryRequirements(ctx.device(), m_reflUboBuffers[i], &req);
    memType = ctx.findMemoryType(req.memoryTypeBits,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No host-visible memory for mirror UBO");
      return false;
    }
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &m_reflUboMemories[i]) != VK_SUCCESS ||
        vkBindBufferMemory(ctx.device(), m_reflUboBuffers[i], m_reflUboMemories[i], 0) != VK_SUCCESS ||
        vkMapMemory(ctx.device(), m_reflUboMemories[i], 0, size, 0, &m_reflUboMapped[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "mirror UBO setup failed");
      return false;
    }
    std::memset(m_reflUboMapped[i], 0, size);

    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout;
    if (vkAllocateDescriptorSets(ctx.device(), &ai, &m_reflDescriptorSets[i]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateDescriptorSets failed for mirror scene");
      return false;
    }
    VkDescriptorBufferInfo rdbi{m_reflUboBuffers[i], 0, size};
    VkWriteDescriptorSet rw{};
    rw.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    rw.dstSet = m_reflDescriptorSets[i];
    rw.dstBinding = 0;
    rw.descriptorCount = 1;
    rw.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    rw.pBufferInfo = &rdbi;
    vkUpdateDescriptorSets(ctx.device(), 1, &rw, 0, nullptr);
  }

  // Binding 1 (reflection sampler) points at the reflection color view.
  if (!updateReflectionDescriptors()) return false;
  return true;
}

bool ScenePass::updateReflectionDescriptors() {
  if (m_reflSampler == VK_NULL_HANDLE || m_reflColor.view == VK_NULL_HANDLE) return false;
  const size_t n = m_reflDescriptorSets.size();
  std::vector<VkDescriptorImageInfo> infos(n);
  // Two writes per frame-in-flight: the mirror pass set AND the main scene
  // set (the water shader samples the same reflection target via binding 1).
  std::vector<VkWriteDescriptorSet> writes(n * 2);
  for (size_t i = 0; i < n; ++i) {
    infos[i] = {};
    infos[i].imageView = m_reflColor.view;
    infos[i].sampler = m_reflSampler;
    infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    writes[i * 2] = {};
    writes[i * 2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i * 2].dstSet = m_reflDescriptorSets[i];
    writes[i * 2].dstBinding = 1;
    writes[i * 2].descriptorCount = 1;
    writes[i * 2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i * 2].pImageInfo = &infos[i];

    writes[i * 2 + 1] = {};
    writes[i * 2 + 1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i * 2 + 1].dstSet = m_descriptorSets[i];
    writes[i * 2 + 1].dstBinding = 1;
    writes[i * 2 + 1].descriptorCount = 1;
    writes[i * 2 + 1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i * 2 + 1].pImageInfo = &infos[i];
  }
  vkUpdateDescriptorSets(m_ctx->device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
  return true;
}

bool ScenePass::createReflectionTargets(VulkanContext& ctx) {
  m_reflWidth = std::max(1u, m_width / 2);
  m_reflHeight = std::max(1u, m_height / 2);
  VkPhysicalDevice mem = ctx.physicalDevice();
  m_reflColor.format = chooseFormat(mem, {VK_FORMAT_R16G16B16A16_SFLOAT,
                                          VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                                          VK_FORMAT_B8G8R8A8_UNORM},
                                    VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
  m_reflMatInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
  m_reflDepth.format = chooseFormat(mem, {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT},
                                    VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
  if (m_reflColor.format == VK_FORMAT_UNDEFINED || m_reflDepth.format == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "No suitable reflection target formats");
    return false;
  }

  auto createImage = [&](VkFormat fmt, VkImageUsageFlags usage,
                         VkImageAspectFlags aspect,
                         OffscreenImage& img) -> bool {
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {m_reflWidth, m_reflHeight, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(ctx.device(), &ici, nullptr, &img.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(ctx.device(), img.image, &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) { vkDestroyImage(ctx.device(), img.image, nullptr); img.image = VK_NULL_HANDLE; return false; }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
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
    iv.subresourceRange = {aspect, 0, 1, 0, 1};
    if (vkCreateImageView(ctx.device(), &iv, nullptr, &img.view) != VK_SUCCESS) {
      vkFreeMemory(ctx.device(), img.memory, nullptr);
      vkDestroyImage(ctx.device(), img.image, nullptr);
      img.memory = VK_NULL_HANDLE; img.image = VK_NULL_HANDLE;
      return false;
    }
    return true;
  };

  if (!createImage(m_reflColor.format,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                   VK_IMAGE_ASPECT_COLOR_BIT, m_reflColor)) return false;
  if (!createImage(m_reflMatInfo.format,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                   VK_IMAGE_ASPECT_COLOR_BIT, m_reflMatInfo)) return false;
  if (!createImage(m_reflDepth.format,
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                   VK_IMAGE_ASPECT_DEPTH_BIT, m_reflDepth)) return false;
  return true;
}

bool ScenePass::createReflectionFramebuffer(VulkanContext& ctx) {
  if (m_reflFramebuffer != VK_NULL_HANDLE) return true;
  std::array<VkImageView, 3> attachments = {
      m_reflColor.view, m_reflMatInfo.view, m_reflDepth.view};
  VkFramebufferCreateInfo fb{};
  fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fb.renderPass = m_renderPass;
  fb.attachmentCount = 3;
  fb.pAttachments = attachments.data();
  fb.width = m_reflWidth;
  fb.height = m_reflHeight;
  fb.layers = 1;
  if (vkCreateFramebuffer(ctx.device(), &fb, nullptr, &m_reflFramebuffer) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "reflection framebuffer create failed");
    return false;
  }
  return true;
}

void ScenePass::destroyReflectionTargets() {
  if (m_ctx == nullptr) return;
  auto destroy = [&](OffscreenImage& img) {
    if (img.view != VK_NULL_HANDLE) { vkDestroyImageView(m_ctx->device(), img.view, nullptr); img.view = VK_NULL_HANDLE; }
    if (img.image != VK_NULL_HANDLE) { vkDestroyImage(m_ctx->device(), img.image, nullptr); img.image = VK_NULL_HANDLE; }
    if (img.memory != VK_NULL_HANDLE) { vkFreeMemory(m_ctx->device(), img.memory, nullptr); img.memory = VK_NULL_HANDLE; }
    img.format = VK_FORMAT_UNDEFINED;
  };
  if (m_reflFramebuffer != VK_NULL_HANDLE) {
    vkDestroyFramebuffer(m_ctx->device(), m_reflFramebuffer, nullptr);
    m_reflFramebuffer = VK_NULL_HANDLE;
  }
  destroy(m_reflColor);
  destroy(m_reflMatInfo);
  destroy(m_reflDepth);
}

void ScenePass::destroyReflectionGeometry() {
  if (m_ctx == nullptr) return;
  if (m_reflVertexBuffer != VK_NULL_HANDLE) vkDestroyBuffer(m_ctx->device(), m_reflVertexBuffer, nullptr);
  if (m_reflIndexBuffer != VK_NULL_HANDLE) vkDestroyBuffer(m_ctx->device(), m_reflIndexBuffer, nullptr);
  if (m_reflVertexMemory != VK_NULL_HANDLE) vkFreeMemory(m_ctx->device(), m_reflVertexMemory, nullptr);
  if (m_reflIndexMemory != VK_NULL_HANDLE) vkFreeMemory(m_ctx->device(), m_reflIndexMemory, nullptr);
  m_reflVertexBuffer = VK_NULL_HANDLE;
  m_reflIndexBuffer = VK_NULL_HANDLE;
  m_reflVertexMemory = VK_NULL_HANDLE;
  m_reflIndexMemory = VK_NULL_HANDLE;
  m_reflVerts.clear();
  m_reflIndices.clear();
  m_reflDraws.clear();
}

void ScenePass::destroyUniformBuffers() {
  if (m_ctx == nullptr) return;
  for (auto& mem : m_uboMemories) {
    if (mem != VK_NULL_HANDLE) vkFreeMemory(m_ctx->device(), mem, nullptr);
  }
  for (auto& buf : m_uboBuffers) {
    if (buf != VK_NULL_HANDLE) vkDestroyBuffer(m_ctx->device(), buf, nullptr);
  }
  m_uboBuffers.clear();
  m_uboMemories.clear();
  m_uboMapped.clear();
  m_descriptorSets.clear();
  for (auto& mem : m_reflUboMemories) {
    if (mem != VK_NULL_HANDLE) vkFreeMemory(m_ctx->device(), mem, nullptr);
  }
  for (auto& buf : m_reflUboBuffers) {
    if (buf != VK_NULL_HANDLE) vkDestroyBuffer(m_ctx->device(), buf, nullptr);
  }
  m_reflUboBuffers.clear();
  m_reflUboMemories.clear();
  m_reflUboMapped.clear();
  m_reflDescriptorSets.clear();
  if (m_reflSampler != VK_NULL_HANDLE) {
    vkDestroySampler(m_ctx->device(), m_reflSampler, nullptr);
    m_reflSampler = VK_NULL_HANDLE;
  }
}

bool ScenePass::createPipeline(VulkanContext& ctx) {
  VkPipelineLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  li.setLayoutCount = 1;
  li.pSetLayouts = &m_descriptorLayout;
  if (vkCreatePipelineLayout(ctx.device(), &li, nullptr, &m_pipelineLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreatePipelineLayout failed for ScenePass");
    return false;
  }

  GF_LOG_INFO(kTag, "pipeline: layout ok, loading shaders");
  const char* spvRoot = GLYPHFALL_SHADERS_ROOT "/spv/";
  VkShaderModule vert = ctx.loadShaderModule(std::string(spvRoot) + "scene.vert.spv");
  VkShaderModule frag = ctx.loadShaderModule(std::string(spvRoot) + "scene.frag.spv");
  if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
    if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device(), vert, nullptr);
    if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device(), frag, nullptr);
    GF_LOG_ERROR(kTag, "scene.vert.spv / scene.frag.spv missing — build shaders first");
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

  VkVertexInputBindingDescription bind{};
  bind.binding = 0;
  bind.stride = kVertexStride;
  bind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

  std::array<VkVertexInputAttributeDescription, 4> attrs{};
  attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
  attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};
  attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 24};
  attrs[3] = {3, 0, VK_FORMAT_R32_SFLOAT, 32};

  VkPipelineVertexInputStateCreateInfo vi{};
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &bind;
  vi.vertexAttributeDescriptionCount = 4;
  vi.pVertexAttributeDescriptions = attrs.data();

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
  // No backface culling: the low-poly scene is tiny, and double-sided drawing
  // makes winding mistakes non-fatal (depth still resolves occlusion).
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.lineWidth = 1.0f;

  VkPipelineMultisampleStateCreateInfo ms{};
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

  VkPipelineDepthStencilStateCreateInfo ds{};
  ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  ds.depthTestEnable = VK_TRUE;
  ds.depthWriteEnable = VK_TRUE;
  ds.depthCompareOp = VK_COMPARE_OP_LESS;

  // Render pass has 3 attachments (HDR color, material info, depth): the
  // blend state must describe BOTH color attachments — a count mismatch is an
  // instant driver crash on some Vulkan implementations.
  VkPipelineColorBlendAttachmentState blendAtts[2]{};
  blendAtts[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  // Material-info target MUST be writable: colorWriteMask = 0 discards the
  // shader's outMatInfo writes and leaves the buffer empty (breaking the
  // material-aware ASCII pass).
  blendAtts[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  blendAtts[1].blendEnable = VK_FALSE; // raw writes, no blending
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 2;
  cb.pAttachments = blendAtts;

  VkGraphicsPipelineCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pi.stageCount = 2;
  pi.pStages = stages;
  pi.pVertexInputState = &vi;
  pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vp;
  pi.pRasterizationState = &rs;
  pi.pMultisampleState = &ms;
  pi.pDepthStencilState = &ds;
  pi.pColorBlendState = &cb;
  pi.layout = m_pipelineLayout;
  pi.renderPass = m_renderPass;

  // Viewport/scissor are set per-draw via vkCmdSetViewport/Scissor, so the
  // pipeline must declare them dynamic — with viewportCount=1 and null
  // pViewports and no dynamic state, drivers dereference null and crash.
  const VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dynStates;
  pi.pDynamicState = &dyn;

  GF_LOG_INFO(kTag, "pipeline: calling vkCreateGraphicsPipelines");
  VkResult res = vkCreateGraphicsPipelines(ctx.device(), VK_NULL_HANDLE, 1, &pi, nullptr, &m_pipeline);
  GF_LOG_INFO(kTag, "pipeline: vkCreateGraphicsPipelines returned");
  vkDestroyShaderModule(ctx.device(), vert, nullptr);
  vkDestroyShaderModule(ctx.device(), frag, nullptr);
  if (res != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateGraphicsPipelines failed for ScenePass (%d)", static_cast<int>(res));
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Geometry upload
// ---------------------------------------------------------------------------

void ScenePass::bakeMeshes(const std::vector<assets::Mesh>& meshes,
                           std::vector<uint8_t>& outVerts,
                           std::vector<uint32_t>& outIndices,
                           std::vector<DrawCall>& outDraws) const {
  for (const assets::Mesh& mesh : meshes) {
    if (mesh.Indices.empty()) continue;
    outDraws.push_back(DrawCall{
        static_cast<uint32_t>(outIndices.size()),
        static_cast<uint32_t>(mesh.Indices.size())});

    // Vertices may be non-interleaved; rebuild them interleaved so the GPU
    // buffer matches scene.vert's single binding.
    const size_t count = mesh.Vertices.size();
    const size_t baseVert = outVerts.size() / kVertexStride;
    outVerts.resize(outVerts.size() + count * kVertexStride);
    uint8_t* dst = outVerts.data() + baseVert * kVertexStride;
    for (size_t i = 0; i < count; ++i) {
      const assets::MeshVertex& v = mesh.Vertices[i];
      std::memcpy(dst + 0, &v.Position, 12);
      std::memcpy(dst + 12, &v.Normal, 12);
      std::memcpy(dst + 24, &v.UV, 8);
      // MaterialId is an enum : uint32_t, but the vertex attribute is
      // R32_SFLOAT — copying the raw integer bits made every id decode as
      // ~0.0, so the shader saw MAT_STONE everywhere (gray scene, matHist
      // all-stone). Convert to float before packing.
      const float matF = static_cast<float>(v.Material);
      std::memcpy(dst + 32, &matF, 4);
      dst += kVertexStride;
    }

    size_t baseIdx = outIndices.size();
    outIndices.resize(outIndices.size() + mesh.Indices.size());
    for (size_t i = 0; i < mesh.Indices.size(); ++i) {
      outIndices[baseIdx + i] = static_cast<uint32_t>(baseVert) + mesh.Indices[i];
    }
  }
}

bool ScenePass::ensureGeometryBuffers(VulkanContext& ctx, VkDeviceSize vertBytes,
                                      VkDeviceSize idxBytes) {
  if (vertBytes > m_vertexCapacity) {
    if (m_vertexBuffer != VK_NULL_HANDLE) {
      vkDestroyBuffer(ctx.device(), m_vertexBuffer, nullptr);
      vkFreeMemory(ctx.device(), m_vertexMemory, nullptr);
    }
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = vertBytes;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_vertexBuffer) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateBuffer failed for vertex buffer");
      return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device(), m_vertexBuffer, &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No device-local memory for vertex buffer");
      return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &m_vertexMemory) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateMemory failed for vertex buffer");
      return false;
    }
    if (vkBindBufferMemory(ctx.device(), m_vertexBuffer, m_vertexMemory, 0) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkBindBufferMemory failed for vertex buffer");
      return false;
    }
    m_vertexCapacity = vertBytes;
  }

  if (idxBytes > m_indexCapacity) {
    if (m_indexBuffer != VK_NULL_HANDLE) {
      vkDestroyBuffer(ctx.device(), m_indexBuffer, nullptr);
      vkFreeMemory(ctx.device(), m_indexMemory, nullptr);
    }
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = idxBytes;
    bi.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_indexBuffer) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateBuffer failed for index buffer");
      return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device(), m_indexBuffer, &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No device-local memory for index buffer");
      return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &m_indexMemory) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateMemory failed for index buffer");
      return false;
    }
    if (vkBindBufferMemory(ctx.device(), m_indexBuffer, m_indexMemory, 0) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkBindBufferMemory failed for index buffer");
      return false;
    }
    m_indexCapacity = idxBytes;
  }

  // Staging: host-visible, reused across frames.
  VkDeviceSize stageBytes = vertBytes + idxBytes + 256;
  if (stageBytes > m_stagingCapacity) {
    if (m_stagingBuffer != VK_NULL_HANDLE) {
      vkDestroyBuffer(ctx.device(), m_stagingBuffer, nullptr);
      vkFreeMemory(ctx.device(), m_stagingMemory, nullptr);
      m_stagingMapped = nullptr;
    }
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = stageBytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_stagingBuffer) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkCreateBuffer failed for staging buffer");
      return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device(), m_stagingBuffer, &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                          | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) {
      GF_LOG_ERROR(kTag, "No host-visible memory for staging buffer");
      return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &m_stagingMemory) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkAllocateMemory failed for staging buffer");
      return false;
    }
    if (vkBindBufferMemory(ctx.device(), m_stagingBuffer, m_stagingMemory, 0) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkBindBufferMemory failed for staging buffer");
      return false;
    }
    if (vkMapMemory(ctx.device(), m_stagingMemory, 0, stageBytes, 0, &m_stagingMapped) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "vkMapMemory failed for staging buffer");
      return false;
    }
    m_stagingCapacity = stageBytes;
  }
  return true;
}

void ScenePass::destroyGeometryBuffers() {
  if (m_ctx == nullptr) return;
  if (m_vertexBuffer != VK_NULL_HANDLE) {
    vkDestroyBuffer(m_ctx->device(), m_vertexBuffer, nullptr);
    m_vertexBuffer = VK_NULL_HANDLE;
  }
  if (m_vertexMemory != VK_NULL_HANDLE) {
    vkFreeMemory(m_ctx->device(), m_vertexMemory, nullptr);
    m_vertexMemory = VK_NULL_HANDLE;
    m_vertexCapacity = 0;
  }
  if (m_indexBuffer != VK_NULL_HANDLE) {
    vkDestroyBuffer(m_ctx->device(), m_indexBuffer, nullptr);
    m_indexBuffer = VK_NULL_HANDLE;
  }
  if (m_indexMemory != VK_NULL_HANDLE) {
    vkFreeMemory(m_ctx->device(), m_indexMemory, nullptr);
    m_indexMemory = VK_NULL_HANDLE;
    m_indexCapacity = 0;
  }
}

void ScenePass::setStaticMeshes(std::vector<assets::Mesh> meshes) {
  m_staticVerts.clear();
  m_staticIndices.clear();
  m_staticDraws.clear();
  bakeMeshes(meshes, m_staticVerts, m_staticIndices, m_staticDraws);
}

void ScenePass::setDynamicMeshes(std::vector<assets::Mesh> meshes) {
  m_dynamicVerts.clear();
  m_dynamicIndices.clear();
  m_dynamicDraws.clear();
  bakeMeshes(meshes, m_dynamicVerts, m_dynamicIndices, m_dynamicDraws);
}

void ScenePass::uploadDynamic() {
  // Rebuild the combined CPU geometry (static baked + dynamic live).
  std::vector<uint8_t> verts;
  std::vector<uint32_t> indices;
  std::vector<DrawCall> draws;
  verts.reserve(m_staticVerts.size() + m_dynamicVerts.size());
  indices.reserve(m_staticIndices.size() + m_dynamicIndices.size());
  draws.reserve(m_staticDraws.size() + m_dynamicDraws.size());

  verts.insert(verts.end(), m_staticVerts.begin(), m_staticVerts.end());
  indices.insert(indices.end(), m_staticIndices.begin(), m_staticIndices.end());
  draws.insert(draws.end(), m_staticDraws.begin(), m_staticDraws.end());

  // Dynamic meshes are baked into their own buffers with vertex indices
  // starting at 0; in the combined buffer their vertices live at dynVertBase.
  // The old code only shifted the draw's indexOffset (by the static INDEX
  // count), so dynamic indices pointed into the static vertex range — the
  // player/dummy drew as giant garbage triangles covering the screen.
  const uint32_t dynVertBase = static_cast<uint32_t>(m_staticVerts.size() / kVertexStride);
  verts.insert(verts.end(), m_dynamicVerts.begin(), m_dynamicVerts.end());
  const size_t dynIdxBase = indices.size();
  indices.insert(indices.end(), m_dynamicIndices.begin(), m_dynamicIndices.end());
  for (size_t i = dynIdxBase; i < indices.size(); ++i)
    indices[i] += dynVertBase;
  for (const DrawCall& dc : m_dynamicDraws) {
    DrawCall shifted{dc.indexOffset + static_cast<uint32_t>(dynIdxBase),
                     dc.indexCount};
    draws.push_back(shifted);
  }

  VkDeviceSize vertBytes = static_cast<VkDeviceSize>(verts.size());
  VkDeviceSize idxBytes = static_cast<VkDeviceSize>(indices.size()) * 4;
  if (verts.empty() || indices.empty()) {
    m_drawCalls = std::move(draws);
    return;
  }
  if (!ensureGeometryBuffers(*m_ctx, vertBytes, idxBytes)) return;

  std::memcpy(m_stagingMapped, verts.data(), vertBytes);
  std::memcpy(static_cast<uint8_t*>(m_stagingMapped) + vertBytes,
              indices.data(), idxBytes);

  // Upload happens on the next command buffer record; keep the CPU copies so
  // recordScene can issue the copy without re-baking.
  m_frameVerts = std::move(verts);
  m_frameIndices = std::move(indices);
  m_frameDraws = std::move(draws);
}

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

void ScenePass::setReflectionMeshes(std::vector<assets::Mesh> meshes) {
  bakeMeshes(meshes, m_reflVerts, m_reflIndices, m_reflDraws);
  if (m_ctx) uploadReflectionGeometry(*m_ctx);
}

bool ScenePass::uploadReflectionGeometry(VulkanContext& ctx) {
  const VkDeviceSize vertBytes = m_reflVerts.size();
  const VkDeviceSize idxBytes = static_cast<VkDeviceSize>(m_reflIndices.size()) * 4;
  if (vertBytes == 0 || idxBytes == 0) return true;

  auto makeBuf = [&](VkDeviceSize size, VkBufferUsageFlags usage,
                     VkBuffer& buf, VkDeviceMemory& mem) -> bool {
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device(), buf, &req);
    uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) return false;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &mem) != VK_SUCCESS) return false;
    return vkBindBufferMemory(ctx.device(), buf, mem, 0) == VK_SUCCESS;
  };

  if (!makeBuf(vertBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, m_reflVertexBuffer, m_reflVertexMemory) ||
      !makeBuf(idxBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, m_reflIndexBuffer, m_reflIndexMemory)) {
    GF_LOG_ERROR(kTag, "reflection geometry buffers create failed");
    return false;
  }

  // One staging upload through the shared staging buffer.
  if (m_stagingCapacity < vertBytes + idxBytes) {
    if (m_stagingBuffer != VK_NULL_HANDLE) {
      vkDestroyBuffer(ctx.device(), m_stagingBuffer, nullptr);
      vkFreeMemory(ctx.device(), m_stagingMemory, nullptr);
      m_stagingMapped = nullptr;
    }
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = vertBytes + idxBytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = bi.size;
    mai.memoryTypeIndex = ctx.findMemoryType(0xFFFFFFFF,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkCreateBuffer(ctx.device(), &bi, nullptr, &m_stagingBuffer) != VK_SUCCESS ||
        vkAllocateMemory(ctx.device(), &mai, nullptr, &m_stagingMemory) != VK_SUCCESS ||
        vkBindBufferMemory(ctx.device(), m_stagingBuffer, m_stagingMemory, 0) != VK_SUCCESS ||
        vkMapMemory(ctx.device(), m_stagingMemory, 0, bi.size, 0, &m_stagingMapped) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "reflection staging realloc failed");
      return false;
    }
    m_stagingCapacity = bi.size;
  }
  std::memcpy(m_stagingMapped, m_reflVerts.data(), vertBytes);
  std::memcpy(static_cast<uint8_t*>(m_stagingMapped) + vertBytes, m_reflIndices.data(), idxBytes);

  VkCommandBufferAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = ctx.commandPool();
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  if (vkAllocateCommandBuffers(ctx.device(), &ai, &cb) != VK_SUCCESS) return false;
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bi);
  VkBufferCopy copies[2] = {{0, 0, vertBytes}, {vertBytes, 0, idxBytes}};
  vkCmdCopyBuffer(cb, m_stagingBuffer, m_reflVertexBuffer, 1, &copies[0]);
  vkCmdCopyBuffer(cb, m_stagingBuffer, m_reflIndexBuffer, 1, &copies[1]);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  vkQueueSubmit(ctx.graphicsQueue(), 1, &si, VK_NULL_HANDLE);
  vkQueueWaitIdle(ctx.graphicsQueue());
  vkFreeCommandBuffers(ctx.device(), ctx.commandPool(), 1, &cb);
  GF_LOG_INFO(kTag, "reflection geometry uploaded: %zu draws, %zu verts", m_reflDraws.size(), vertBytes / kVertexStride);
  return true;
}

void ScenePass::recordReflection(VkCommandBuffer cb, uint32_t frameIndex) {
  if (m_reflDraws.empty() || m_reflFramebuffer == VK_NULL_HANDLE) return;

  // Mirror UBO: same lighting/time, but the projection is the MIRRORED one
  // (scene.vert multiplies by viewProj, so swap it in for this pass).
  SceneUBO mirror = m_ubo;
  mirror.viewProj = m_ubo.mirrorViewProj;
  std::memcpy(m_reflUboMapped[frameIndex], &mirror, sizeof(SceneUBO));

  VkBufferMemoryBarrier2 uboBarrier{};
  uboBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
  uboBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  uboBarrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  uboBarrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT
                             | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT
                             | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  uboBarrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT
                             | VK_ACCESS_2_INDEX_READ_BIT
                             | VK_ACCESS_2_UNIFORM_READ_BIT;
  uboBarrier.buffer = m_reflUboBuffers[frameIndex];
  uboBarrier.size = VK_WHOLE_SIZE;
  VkDependencyInfo dep{};
  dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep.bufferMemoryBarrierCount = 1;
  dep.pBufferMemoryBarriers = &uboBarrier;
  vkCmdPipelineBarrier2(cb, &dep);

  VkClearValue clears[3] = {};
  {
    // Deep night-sky blue so unobstructed water reads as water, not a void.
    VkClearColorValue sky{};
    sky.float32[0] = 0.020f;
    sky.float32[1] = 0.045f;
    sky.float32[2] = 0.090f;
    sky.float32[3] = 1.0f;
    clears[0].color = sky;
    clears[1].color = sky;
    clears[2].depthStencil = {1.0f, 0};
  }
  VkRenderPassBeginInfo rpBegin{};
  rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rpBegin.renderPass = m_renderPass;
  rpBegin.framebuffer = m_reflFramebuffer;
  rpBegin.renderArea = {{0, 0}, {m_reflWidth, m_reflHeight}};
  rpBegin.clearValueCount = 3;
  rpBegin.pClearValues = clears;
  vkCmdBeginRenderPass(cb, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
  VkViewport viewport{0.0f, 0.0f, static_cast<float>(m_reflWidth),
                      static_cast<float>(m_reflHeight), 0.0f, 1.0f};
  vkCmdSetViewport(cb, 0, 1, &viewport);
  VkRect2D scissor{{0, 0}, {m_reflWidth, m_reflHeight}};
  vkCmdSetScissor(cb, 0, 1, &scissor);

  VkDescriptorSet set = m_reflDescriptorSets[frameIndex];
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout,
                          0, 1, &set, 0, nullptr);

  VkDeviceSize vboOffset = 0;
  vkCmdBindVertexBuffers(cb, 0, 1, &m_reflVertexBuffer, &vboOffset);
  vkCmdBindIndexBuffer(cb, m_reflIndexBuffer, 0, VK_INDEX_TYPE_UINT32);

  for (const DrawCall& dc : m_reflDraws) {
    vkCmdDrawIndexed(cb, dc.indexCount, 1, dc.indexOffset, 0, 0);
  }

  vkCmdEndRenderPass(cb);

  // The render pass leaves the reflection target SHADER_READ_ONLY; order the
  // writes against the scene pass that samples it.
  VkImageMemoryBarrier2 imgBarrier{};
  imgBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  imgBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  imgBarrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  imgBarrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  imgBarrier.dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
  imgBarrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  imgBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  imgBarrier.image = m_reflColor.image;
  imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo imgDep{};
  imgDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  imgDep.imageMemoryBarrierCount = 1;
  imgDep.pImageMemoryBarriers = &imgBarrier;
  vkCmdPipelineBarrier2(cb, &imgDep);
}

void ScenePass::recordScene(VkCommandBuffer cb, uint32_t frameIndex) {
  static int s_recLog = 0;
  if (s_recLog < 3) {
    ++s_recLog;
    GF_LOG_INFO(kTag, "recordScene #%d: draws=%zu verts=%zu idx=%zu fb=%p rp=%p",
                s_recLog, m_frameDraws.size(), m_frameVerts.size(),
                m_frameIndices.size(), (void*)m_framebuffer, (void*)m_renderPass);
  }
  if (m_frameDraws.empty()) return;

  // Host-coherent UBO: the mapped pointer is written directly, then ordered
  // against the render pass by a buffer barrier below.
  std::memcpy(m_uboMapped[frameIndex], &m_ubo, sizeof(SceneUBO));

  const VkDeviceSize vertBytes = static_cast<VkDeviceSize>(m_frameVerts.size());
  const VkDeviceSize idxBytes = static_cast<VkDeviceSize>(m_frameIndices.size()) * 4;
  if (vertBytes == 0 || idxBytes == 0) return;

  // Staging -> device-local geometry. Vertices and indices share one staging
  // buffer (verts first, then indices); the copies below point at each slice.
  std::memcpy(m_stagingMapped, m_frameVerts.data(), vertBytes);
  std::memcpy(static_cast<uint8_t*>(m_stagingMapped) + vertBytes,
              m_frameIndices.data(), idxBytes);

  VkBufferCopy vertCopy{0, 0, vertBytes};
  VkBufferCopy idxCopy{vertBytes, 0, idxBytes};
  vkCmdCopyBuffer(cb, m_stagingBuffer, m_vertexBuffer, 1, &vertCopy);
  vkCmdCopyBuffer(cb, m_stagingBuffer, m_indexBuffer, 1, &idxCopy);

  // Order the copy writes (and the host UBO write) against the render pass.
  VkBufferMemoryBarrier2 barriers[3] = {};
  for (int i = 0; i < 3; ++i) {
    barriers[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barriers[i].srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT
                               | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT
                               | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barriers[i].dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT
                                | VK_ACCESS_2_INDEX_READ_BIT
                                | VK_ACCESS_2_UNIFORM_READ_BIT;
    barriers[i].size = VK_WHOLE_SIZE;
  }
  barriers[0].buffer = m_vertexBuffer;
  barriers[1].buffer = m_indexBuffer;
  barriers[2].buffer = m_uboBuffers[frameIndex];

  VkDependencyInfo dep{};
  dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep.bufferMemoryBarrierCount = 3;
  dep.pBufferMemoryBarriers = barriers;
  vkCmdPipelineBarrier2(cb, &dep);

  VkClearValue clears[3] = {};
  {
    VkClearColorValue sky{};
    // Dark night-sky clear (the ASCII pass paints its own backdrop behind it).
    sky.float32[0] = 0.02f;
    sky.float32[1] = 0.03f;
    sky.float32[2] = 0.05f;
    sky.float32[3] = 1.0f;
    clears[0].color = sky;

    VkClearColorValue rock{};
    rock.float32[0] = 0.5f;
    rock.float32[1] = 0.5f;
    rock.float32[2] = 1.0f;
    rock.float32[3] = 0.0f;
    clears[1].color = rock; // material 0: rock

    clears[2].depthStencil = {1.0f, 0};
  }

  VkRenderPassBeginInfo rpBegin{};
  rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rpBegin.renderPass = m_renderPass;
  rpBegin.framebuffer = m_framebuffer;
  rpBegin.renderArea = {{0, 0}, {m_width, m_height}};
  rpBegin.clearValueCount = 3;
  rpBegin.pClearValues = clears;
  vkCmdBeginRenderPass(cb, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
  VkViewport viewport{0.0f, 0.0f, static_cast<float>(m_width),
                      static_cast<float>(m_height), 0.0f, 1.0f};
  vkCmdSetViewport(cb, 0, 1, &viewport);
  VkRect2D scissor{{0, 0}, {m_width, m_height}};
  vkCmdSetScissor(cb, 0, 1, &scissor);

  VkDescriptorSet set = m_descriptorSets[frameIndex];
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout,
                          0, 1, &set, 0, nullptr);

  VkDeviceSize vboOffset = 0;
  vkCmdBindVertexBuffers(cb, 0, 1, &m_vertexBuffer, &vboOffset);
  vkCmdBindIndexBuffer(cb, m_indexBuffer, 0, VK_INDEX_TYPE_UINT32);

  for (const DrawCall& dc : m_frameDraws) {
    vkCmdDrawIndexed(cb, dc.indexCount, 1, dc.indexOffset, 0, 0);
  }

  vkCmdEndRenderPass(cb);

  // Offscreen images become read-only samples for the ASCII pass (later phase)
  // and the presentation blit reads the HDR target directly.
  VkImageMemoryBarrier2 imgBarrier{};
  imgBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  imgBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
                            | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  imgBarrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
                             | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  imgBarrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT
                            | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  imgBarrier.dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT
                             | VK_ACCESS_2_TRANSFER_READ_BIT;
  imgBarrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  imgBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  imgBarrier.image = m_hdrColor.image;
  imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

  VkDependencyInfo imgDep{};
  imgDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  imgDep.imageMemoryBarrierCount = 1;
  imgDep.pImageMemoryBarriers = &imgBarrier;
  vkCmdPipelineBarrier2(cb, &imgDep);
}

// ---------------------------------------------------------------------------
// Presentation blit (stopgap until the ASCII pass takes over)
// ---------------------------------------------------------------------------

bool ScenePass::createBlitResources(VulkanContext& ctx) {
  const VkFormat swapFormat = ctx.surfaceFormat().format;
  if (swapFormat == VK_FORMAT_UNDEFINED) {
    GF_LOG_ERROR(kTag, "Swapchain format is undefined");
    return false;
  }
  const uint32_t imageCount = ctx.imageCount();

  // --- Render pass: single swapchain-format color attachment ----------------
  VkAttachmentDescription att{};
  att.format = swapFormat;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

  VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};

  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &colorRef;

  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.srcAccessMask = 0;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

  VkRenderPassCreateInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rp.attachmentCount = 1;
  rp.pAttachments = &att;
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  rp.dependencyCount = 1;
  rp.pDependencies = &dep;
  if (vkCreateRenderPass(ctx.device(), &rp, nullptr, &m_blitRenderPass) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateRenderPass failed for blit pass");
    return false;
  }

  // --- Descriptor layout: combined image sampler ----------------------------
  VkDescriptorSetLayoutBinding bind{};
  bind.binding = 0;
  bind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bind.descriptorCount = 1;
  bind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

  VkDescriptorSetLayoutCreateInfo dli{};
  dli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  dli.bindingCount = 1;
  dli.pBindings = &bind;
  if (vkCreateDescriptorSetLayout(ctx.device(), &dli, nullptr,
                                  &m_blitDescriptorLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateDescriptorSetLayout failed for blit pass");
    return false;
  }

  VkPipelineLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  li.setLayoutCount = 1;
  li.pSetLayouts = &m_blitDescriptorLayout;
  if (vkCreatePipelineLayout(ctx.device(), &li, nullptr,
                             &m_blitPipelineLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreatePipelineLayout failed for blit pass");
    return false;
  }

  // --- Sampler: bilinear over the HDR target -------------------------------
  VkSamplerCreateInfo sc{};
  sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  sc.magFilter = VK_FILTER_LINEAR;
  sc.minFilter = VK_FILTER_LINEAR;
  sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sc.maxLod = 0.0f;
  if (vkCreateSampler(ctx.device(), &sc, nullptr, &m_blitSampler) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateSampler failed for blit pass");
    return false;
  }

  // --- Pipeline -------------------------------------------------------------
  const char* spvRoot = GLYPHFALL_SHADERS_ROOT "/spv/";
  VkShaderModule vert = ctx.loadShaderModule(std::string(spvRoot) + "blit.vert.spv");
  VkShaderModule frag = ctx.loadShaderModule(std::string(spvRoot) + "blit.frag.spv");
  if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
    if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device(), vert, nullptr);
    if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(ctx.device(), frag, nullptr);
    GF_LOG_ERROR(kTag, "blit.vert.spv / blit.frag.spv missing — build shaders first");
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

  VkPipelineDepthStencilStateCreateInfo ds{};
  ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

  VkPipelineColorBlendAttachmentState blendAtt{};
  blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                          | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &blendAtt;

  VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dynStates;

  VkGraphicsPipelineCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pi.stageCount = 2;
  pi.pStages = stages;
  pi.pVertexInputState = &vi;
  pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vp;
  pi.pRasterizationState = &rs;
  pi.pMultisampleState = &ms;
  pi.pDepthStencilState = &ds;
  pi.pColorBlendState = &cb;
  pi.pDynamicState = &dyn;
  pi.layout = m_blitPipelineLayout;
  pi.renderPass = m_blitRenderPass;
  pi.subpass = 0;
  if (vkCreateGraphicsPipelines(ctx.device(), VK_NULL_HANDLE, 1, &pi,
                                nullptr, &m_blitPipeline) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "vkCreateGraphicsPipelines failed for blit pass");
    vkDestroyShaderModule(ctx.device(), vert, nullptr);
    vkDestroyShaderModule(ctx.device(), frag, nullptr);
    return false;
  }
  vkDestroyShaderModule(ctx.device(), vert, nullptr);
  vkDestroyShaderModule(ctx.device(), frag, nullptr);

  // --- Per-swapchain-image descriptor sets ----------------------------------
  m_blitDescriptorSets.resize(imageCount);
  std::array<VkDescriptorSetLayout, 1> layouts = {m_blitDescriptorLayout};
  VkDescriptorSetAllocateInfo alloc{};
  alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  alloc.descriptorPool = ctx.descriptorPool();
  alloc.descriptorSetCount = 1;
  alloc.pSetLayouts = layouts.data();
  for (uint32_t i = 0; i < imageCount; ++i) {
    if (vkAllocateDescriptorSets(ctx.device(), &alloc, &m_blitDescriptorSets[i])
        != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "Descriptor set alloc failed for blit image %d", i);
      return false;
    }
    VkDescriptorImageInfo di{};
    // Source = offscreen HDR scene target (finalLayout made it
    // SHADER_READ_ONLY_OPTIMAL at the end of the scene render pass).
    // Binding the swapchain view here made the blit sample the very image
    // it writes into (cleared to black) -> solid black screen.
    di.imageView = m_hdrColor.view;
    di.sampler = m_blitSampler;
    di.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = m_blitDescriptorSets[i];
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &di;
    vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
  }

  m_blitExtent = ctx.swapchainExtent();
  GF_LOG_INFO(kTag, "Blit resources created for %d swapchain images", imageCount);
  return true;
}

void ScenePass::destroyBlitResources() {
  if (m_ctx == nullptr) return;
  VkDevice device = m_device;

  for (VkFramebuffer fb : m_blitFramebuffers) {
    if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(device, fb, nullptr);
  }
  m_blitFramebuffers.clear();

  if (m_blitPipeline != VK_NULL_HANDLE) {
    vkDestroyPipeline(device, m_blitPipeline, nullptr);
    m_blitPipeline = VK_NULL_HANDLE;
  }
  if (m_blitPipelineLayout != VK_NULL_HANDLE) {
    vkDestroyPipelineLayout(device, m_blitPipelineLayout, nullptr);
    m_blitPipelineLayout = VK_NULL_HANDLE;
  }
  if (m_blitDescriptorLayout != VK_NULL_HANDLE) {
    vkDestroyDescriptorSetLayout(device, m_blitDescriptorLayout, nullptr);
    m_blitDescriptorLayout = VK_NULL_HANDLE;
  }
  if (m_blitSampler != VK_NULL_HANDLE) {
    vkDestroySampler(device, m_blitSampler, nullptr);
    m_blitSampler = VK_NULL_HANDLE;
  }
  if (m_blitRenderPass != VK_NULL_HANDLE) {
    vkDestroyRenderPass(device, m_blitRenderPass, nullptr);
    m_blitRenderPass = VK_NULL_HANDLE;
  }
  m_blitDescriptorSets.clear();
  m_blitExtent = {0, 0};
}

VkFramebuffer ScenePass::getOrCreateBlitFramebuffer(VulkanContext& ctx,
                                                    uint32_t imageIndex) {
  const uint32_t imageCount = ctx.imageCount();
  const VkExtent2D ext = ctx.swapchainExtent();

  // Rebuild all framebuffers if the swapchain was resized.
  const bool needRebuild =
      m_blitFramebuffers.size() != imageCount || m_blitExtent.width != ext.width
      || m_blitExtent.height != ext.height;
  if (needRebuild) {
    for (VkFramebuffer fb : m_blitFramebuffers) {
      if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(ctx.device(), fb, nullptr);
    }
    m_blitFramebuffers.assign(imageCount, VK_NULL_HANDLE);
    m_blitExtent = ext;
  }

  if (m_blitFramebuffers[imageIndex] != VK_NULL_HANDLE) {
    return m_blitFramebuffers[imageIndex];
  }

  VkFramebufferCreateInfo fb{};
  fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fb.renderPass = m_blitRenderPass;
  fb.attachmentCount = 1;
  fb.pAttachments = &ctx.swapchainImageViews()[imageIndex];
  fb.width = ext.width;
  fb.height = ext.height;
  fb.layers = 1;
  if (vkCreateFramebuffer(ctx.device(), &fb, nullptr,
                          &m_blitFramebuffers[imageIndex]) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "Blit framebuffer create failed for image %d", imageIndex);
    return VK_NULL_HANDLE;
  }
  return m_blitFramebuffers[imageIndex];
}

void ScenePass::blitToSwapchain(VkCommandBuffer cb, uint32_t imageIndex) {
  VkFramebuffer fb = getOrCreateBlitFramebuffer(*m_ctx, imageIndex);
  if (fb == VK_NULL_HANDLE) return;

  VkClearValue clear{};
  clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};

  VkRenderPassBeginInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rp.renderPass = m_blitRenderPass;
  rp.framebuffer = fb;
  rp.renderArea = {{0, 0}, m_blitExtent};
  rp.clearValueCount = 1;
  rp.pClearValues = &clear;
  vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blitPipeline);
  VkViewport viewport{0.0f, 0.0f, static_cast<float>(m_blitExtent.width),
                      static_cast<float>(m_blitExtent.height), 0.0f, 1.0f};
  vkCmdSetViewport(cb, 0, 1, &viewport);
  VkRect2D scissor{{0, 0}, m_blitExtent};
  vkCmdSetScissor(cb, 0, 1, &scissor);

  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          m_blitPipelineLayout, 0, 1,
                          &m_blitDescriptorSets[imageIndex], 0, nullptr);
  vkCmdDraw(cb, 3, 1, 0, 0);

  vkCmdEndRenderPass(cb);
}

// ---------------------------------------------------------------------------
// DEBUG: one-shot HDR target -> PPM dump. Creates a private command pool,
// copies the RGBA16F HDR image into a linear host-visible image, waits on a
// fence and writes a binary PPM (RGB8, values clamped to [0,4] and scaled).
// ---------------------------------------------------------------------------
void ScenePass::dumpHDR(const char* path) {
  if (m_ctx == nullptr || m_hdrColor.image == VK_NULL_HANDLE || m_width == 0) return;
  VkDevice d = m_ctx->device();
  const uint32_t w = m_width, h = m_height;
  GF_LOG_INFO(kTag, "dumpHDR: %ux%u format=%d", w, h, (int)m_hdrColor.format);

  VkImageCreateInfo ii{};
  ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = m_hdrColor.format;
  ii.extent = {w, h, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_LINEAR;
  ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage staging = VK_NULL_HANDLE;
  if (vkCreateImage(d, &ii, nullptr, &staging) != VK_SUCCESS) return;
  VkMemoryRequirements req{};
  vkGetImageMemoryRequirements(d, staging, &req);
  VkMemoryAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = m_ctx->findMemoryType(
      req.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkDeviceMemory mem = VK_NULL_HANDLE;
  if (ai.memoryTypeIndex == UINT32_MAX ||
      vkAllocateMemory(d, &ai, nullptr, &mem) != VK_SUCCESS) {
    vkDestroyImage(d, staging, nullptr);
    return;
  }
  vkBindImageMemory(d, staging, mem, 0);

  VkCommandPoolCreateInfo cpci{};
  cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  cpci.queueFamilyIndex = m_ctx->graphicsQueueFamily();
  cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  VkCommandPool pool = VK_NULL_HANDLE;
  vkCreateCommandPool(d, &cpci, nullptr, &pool);
  VkCommandBufferAllocateInfo ca{};
  ca.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ca.commandPool = pool;
  ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ca.commandBufferCount = 1;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  vkAllocateCommandBuffers(d, &ca, &cb);

  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bi);

  VkImageMemoryBarrier toCopy{};
  toCopy.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  toCopy.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  toCopy.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  toCopy.image = m_hdrColor.image;
  toCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &toCopy);

  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {w, h, 1};
  vkCmdCopyImage(cb, m_hdrColor.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 staging, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

  // Second staging: material-info target, for a material-id histogram.
  VkImageCreateInfo mi{};
  mi.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  mi.imageType = VK_IMAGE_TYPE_2D;
  mi.format = m_matInfo.format;
  mi.extent = {w, h, 1};
  mi.mipLevels = 1;
  mi.arrayLayers = 1;
  mi.samples = VK_SAMPLE_COUNT_1_BIT;
  mi.tiling = VK_IMAGE_TILING_LINEAR;
  mi.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  mi.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage stagingMat = VK_NULL_HANDLE;
  VkDeviceMemory memMat = VK_NULL_HANDLE;
  VkMemoryRequirements matReq{};
  bool haveMat = false;
  if (vkCreateImage(d, &mi, nullptr, &stagingMat) == VK_SUCCESS) {
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(d, stagingMat, &mr);
    matReq = mr;
    VkMemoryAllocateInfo ma{};
    ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ma.allocationSize = mr.size;
    ma.memoryTypeIndex = m_ctx->findMemoryType(
        mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (ma.memoryTypeIndex != UINT32_MAX &&
        vkAllocateMemory(d, &ma, nullptr, &memMat) == VK_SUCCESS) {
      vkBindImageMemory(d, stagingMat, memMat, 0);
      VkImageMemoryBarrier matToCopy{};
      matToCopy.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      matToCopy.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      matToCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      matToCopy.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      matToCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      matToCopy.image = m_matInfo.image;
      matToCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &matToCopy);
      vkCmdCopyImage(cb, m_matInfo.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     stagingMat, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      VkImageMemoryBarrier matToHost{};
      matToHost.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      matToHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      matToHost.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
      matToHost.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      matToHost.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      matToHost.image = stagingMat;
      matToHost.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 0, nullptr, 1,
                           &matToHost);
      haveMat = true;
    }
  }

  VkImageMemoryBarrier toHost{};
  toHost.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  toHost.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
  toHost.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  toHost.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  toHost.image = staging;
  toHost.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 0, nullptr,
                       1, &toHost);
  vkEndCommandBuffer(cb);

  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  VkFenceCreateInfo fc{};
  fc.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  VkFence fence = VK_NULL_HANDLE;
  vkCreateFence(d, &fc, nullptr, &fence);
  vkQueueSubmit(m_ctx->graphicsQueue(), 1, &si, fence);
  vkWaitForFences(d, 1, &fence, VK_TRUE, 2'000'000'000ull);

  // Read rows back and write PPM.
  VkImageSubresource sub{};
  sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  sub.mipLevel = 0;
  sub.arrayLayer = 0;
  VkSubresourceLayout layout{};
  vkGetImageSubresourceLayout(d, staging, &sub, &layout);
  void* mapped = nullptr;
  if (vkMapMemory(d, mem, 0, req.size, 0, &mapped) == VK_SUCCESS && mapped) {
    if (haveMat) {
      VkSubresourceLayout ml{};
      vkGetImageSubresourceLayout(d, stagingMat, &sub, &ml);
      void* mptr = nullptr;
      if (vkMapMemory(d, memMat, 0, matReq.size, 0, &mptr) == VK_SUCCESS && mptr) {
        uint64_t hist[8] = {};
        uint64_t bg = 0;
        const uint8_t* base = static_cast<const uint8_t*>(mptr);
        for (uint32_t y = 0; y < h; y += 4) {
          const uint8_t* row = base + size_t(ml.rowPitch) * y + ml.offset;
          for (uint32_t x = 0; x < w; x += 4) {
            // Clear writes (128,128,255,0); anything with alpha 0 + that rgb is sky.
            if (row[x * 4 + 0] > 120 && row[x * 4 + 0] < 136 &&
                row[x * 4 + 2] > 250 && row[x * 4 + 3] == 0) {
              ++bg;
              continue;
            }
            int id = row[x * 4 + 3]; // alpha holds id (0..7) written as id/255
            if (id < 8) hist[id]++;
          }
        }
        GF_LOG_INFO(kTag, "matHist bg=%llu stone=%llu moss=%llu water=%llu magic=%llu metal=%llu wood=%llu flesh=%llu ground=%llu",
                    (unsigned long long)bg,
                    (unsigned long long)hist[0], (unsigned long long)hist[1],
                    (unsigned long long)hist[2], (unsigned long long)hist[3],
                    (unsigned long long)hist[4], (unsigned long long)hist[5],
                    (unsigned long long)hist[6], (unsigned long long)hist[7]);
        vkUnmapMemory(d, memMat);
      }
    }
    {
      // Sample a few pixels as raw 16-bit words to identify the true format.
      const uint8_t* mid = static_cast<const uint8_t*>(mapped) +
                           size_t(layout.rowPitch) * (h / 2) + layout.offset;
      const uint16_t* mw = reinterpret_cast<const uint16_t*>(mid) + (w / 2) * 4;
      const uint8_t* corner = static_cast<const uint8_t*>(mapped) + layout.offset;
      const uint16_t* cw = reinterpret_cast<const uint16_t*>(corner);
      GF_LOG_INFO(kTag,
                  "dumpHDR rowPitch=%u offset=%llu mid=%04x,%04x,%04x,%04x corner=%04x,%04x,%04x,%04x",
                  layout.rowPitch, (unsigned long long)layout.offset, mw[0], mw[1], mw[2],
                  mw[3], cw[0], cw[1], cw[2], cw[3]);
    }
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") == 0 && f) {
      fprintf(f, "P6\n%u %u\n255\n", w, h);
      const uint8_t* base = static_cast<const uint8_t*>(mapped);
      std::vector<uint8_t> row(size_t(w) * 4);
      for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* src = base + size_t(layout.rowPitch) * y + layout.offset;
        // Format is RGBA16 SFLOAT on this driver; interpret as half floats.
        const uint16_t* half = reinterpret_cast<const uint16_t*>(src);
        for (uint32_t x = 0; x < w; ++x) {
          // IEEE half -> float via exponent/mantissa (portable, no intrinsics).
          auto dec = [](uint16_t hv) -> float {
            const uint32_t sign = uint32_t(hv & 0x8000) << 16;
            const uint32_t exp = (hv >> 10) & 0x1F;
            const uint32_t man = hv & 0x3FF;
            uint32_t bits;
            if (exp == 0) bits = sign; // subnormals ~ 0 here
            else if (exp == 31) bits = sign | 0x7F800000u | (man << 13);
            else bits = sign | ((exp + 112) << 23) | (man << 13);
            float v;
            std::memcpy(&v, &bits, 4);
            return v;
          };
          float r = dec(half[x * 4 + 0]);
          float g = dec(half[x * 4 + 1]);
          float b = dec(half[x * 4 + 2]);
          auto enc = [](float v) -> uint8_t {
            v = v / (v + 1.0f); // Reinhard tonemap
            v = v * 255.0f * 2.2f;
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            return static_cast<uint8_t>(v);
          };
          row[x * 4 + 0] = enc(r);
          row[x * 4 + 1] = enc(g);
          row[x * 4 + 2] = enc(b);
        }
        // P6 is RGB: only the first w*3 bytes of the RGBA row go to file.
        fwrite(row.data(), 1, size_t(w) * 3, f);
      }
      fclose(f);
      GF_LOG_INFO(kTag, "HDR dumped to %s (%ux%u)", path, w, h);
    } else if (f) {
      fclose(f);
    }
    vkUnmapMemory(d, mem);
  }

  vkDestroyFence(d, fence, nullptr);
  vkFreeCommandBuffers(d, pool, 1, &cb);
  vkDestroyCommandPool(d, pool, nullptr);
  vkDestroyImage(d, staging, nullptr);
  vkFreeMemory(d, mem, nullptr);
  if (stagingMat != VK_NULL_HANDLE) vkDestroyImage(d, stagingMat, nullptr);
  if (memMat != VK_NULL_HANDLE) vkFreeMemory(d, memMat, nullptr);
}

} // namespace glyphfall::render
