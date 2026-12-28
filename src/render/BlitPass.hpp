// BlitPass.hpp — provisional fullscreen blit: offscreen HDR texture -> swapchain.
//
// Exists so the smoke test (and early ScenePass development) can show actual
// rendered geometry on screen. Phase 2's ASCII pass will replace this call at
// the hook site in main.cpp; this file is then deleted, not extended.
//
// What it does: single fullscreen triangle, sRGB format (no gamma mismatch on
// swapchain images that are sRGB-capable), nearest filtering — the ASCII pass
// wants crisp texel reads anyway.
#pragma once

#include <vulkan/vulkan.h>

namespace glyphfall::render {

class VulkanContext;

class BlitPass {
public:
  BlitPass() = default;
  ~BlitPass() { shutdown(); }
  BlitPass(const BlitPass&) = delete;
  BlitPass& operator=(const BlitPass&) = delete;

  // Creates the fullscreen pipeline. depth = false for color-only sources.
  bool initialize(VulkanContext& ctx, bool hasDepth);
  void shutdown();

  // Records a blit of `source` into the swapchain image `imageIndex`.
  // Assumes the swapchain image is already in TRANSFER_DST_OPTIMAL
  // (i.e. after vkAcquireNextImageKHR, before present).
  void recordBlit(VkCommandBuffer cb, VkImageView source, uint32_t imageIndex);

private:
  VulkanContext* m_ctx = nullptr;
  VkDescriptorSetLayout m_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
  VkPipeline m_pipeline = VK_NULL_HANDLE;
  VkSampler m_sampler = VK_NULL_HANDLE;
};

} // namespace glyphfall::render
