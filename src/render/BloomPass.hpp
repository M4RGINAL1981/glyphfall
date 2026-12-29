// BloomPass.hpp — quarter-res threshold + separable Gaussian glow.
//
// Three fullscreen fragment draws inside one render pass per frame:
//   1. threshold:  HDR scene -> bright target   (keep only luma > threshold)
//   2. blur H:     bright   -> tmp target       (5-tap horizontal Gaussian)
//   3. blur V:     tmp      -> bloom target     (5-tap vertical Gaussian)
// The AsciiPass samples the bloom target additively, so bright structures
// (tower, bonfire, runes) bleed a soft glow into neighbouring character
// cells — the "swamp glow" look without touching the glyph rasterisation.
// Mode/texel/threshold travel as push constants; only the source image
// changes per draw, hence three descriptor sets per frame in flight.
#pragma once

#include "vulkan/vulkan.h"
#include <cstdint>
#include <vector>

namespace glyphfall::render {

class VulkanContext;

class BloomPass {
public:
  BloomPass() = default;
  ~BloomPass() { shutdown(); }
  BloomPass(const BloomPass&) = delete;
  BloomPass& operator=(const BloomPass&) = delete;

  bool initialize(VulkanContext& ctx, uint32_t width, uint32_t height);
  void shutdown();
  bool resize(VulkanContext& ctx, uint32_t width, uint32_t height);

  // HDR target to bloom from (ScenePass::hdrColorView). Repoints binding 0
  // of the first descriptor set of every frame in flight.
  void setSourceView(VkImageView view) noexcept { m_srcView = view; m_srcDirty = true; }
  [[nodiscard]] VkImageView bloomView() const noexcept { return m_bloom.view; }
  [[nodiscard]] VkSampler sampler() const noexcept { return m_sampler; }

  // Uniforms shared by all three draws.
  void setThreshold(float t) { m_threshold = t; }
  void setStrengthUnused() {} // strength lives in the ASCII UBO

  // Records the three-draw bloom chain for one frame in flight.
  void record(VkCommandBuffer cb, uint32_t frameIndex);

private:
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
  };

  bool createTargets(VulkanContext& ctx);
  void destroyTargets();
  bool createResources(VulkanContext& ctx); // render pass, pipeline, sets
  void destroyResources();
  bool updateImageDescriptors();

  VulkanContext* m_ctx = nullptr;
  VkDevice m_device = VK_NULL_HANDLE;
  uint32_t m_width = 0, m_height = 0;
  uint32_t m_framesInFlight = 2;
  float m_threshold = 1.0f;

  Image m_bright, m_tmp, m_bloom;
  VkRenderPass m_renderPass = VK_NULL_HANDLE;
  std::vector<VkFramebuffer> m_framebuffers; // [bright, tmp, bloom]
  VkPipeline m_pipeline = VK_NULL_HANDLE;
  VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_descriptorLayout = VK_NULL_HANDLE;
  VkSampler m_sampler = VK_NULL_HANDLE;
  // sets[frame * 3 + stage]: stage 0 src=HDR, 1 src=bright, 2 src=tmp.
  std::vector<VkDescriptorSet> m_sets;
  VkImageView m_srcView = VK_NULL_HANDLE;
  bool m_srcDirty = true;
};

} // namespace glyphfall::render
