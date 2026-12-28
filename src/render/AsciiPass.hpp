// AsciiPass.hpp — material-aware ASCII post-pass.
//
// Consumes ScenePass HDR color + material-id targets and renders each
// character cell as one glyph from a CPU-generated 16x16 atlas:
//   * luminance picks the glyph from a density ramp (" .:-=+*#%" style);
//   * the material id re-maps the ramp per material (moss = organic, water =
//     sparse animated wave glyphs, magic = bright runes);
//   * cell size scales with camera zoom -> glyph LOD when zooming out/in.
// Fullscreen fragment pass; the glyph atlas is a bound descriptor, no compute.
#pragma once

#include "assets/MeshData.hpp"
#include "glm/glm.hpp"
#include "vulkan/vulkan.h"

#include <cstdint>
#include <vector>

namespace glyphfall::render {

class VulkanContext;

// std140, 48 bytes — matches assets/shaders/ascii.frag.
struct AsciiUBO {
  // Cell size in pixels (x = width, y = height). Zoom scales the grid:
  // closer camera -> bigger cells -> coarser glyphs.
  glm::vec2 cellSize{8.0f, 16.0f};
  // Render resolution in pixels.
  glm::vec2 resolution{0.0f, 0.0f};
  // Elapsed scene time (seconds) — animates water / magic glyphs.
  float time = 0.0f;
  float pad0 = 0.0f;
  // Zoom LOD hint: camera distance normalized (1.0 = default focus).
  float zoomLod = 1.0f;
  float pad1 = 0.0f;
  float pad2 = 0.0f;
  float pad3 = 0.0f;
};

class AsciiPass {
public:
  AsciiPass() = default;
  ~AsciiPass() { shutdown(); }

  AsciiPass(const AsciiPass&) = delete;
  AsciiPass& operator=(const AsciiPass&) = delete;

  // Creates the glyph atlas, samplers, descriptor pool/sets, render pass and
  // the fullscreen ASCII pipeline. width/height = swapchain extent.
  bool initialize(VulkanContext& ctx, uint32_t width, uint32_t height);
  void shutdown();

  // Rebuild framebuffers + UBOs after a swapchain resize.
  bool resize(VulkanContext& ctx, uint32_t width, uint32_t height);

  // --- Uniform state -------------------------------------------------------
  void setCellSize(float cellW, float cellH) { m_ubo.cellSize = {cellW, cellH}; }
  void setTime(float t) { m_ubo.time = t; }
  void setZoomLod(float lod) { m_ubo.zoomLod = lod; }
  // TEMP DEBUG: writes pad1; shader short-circuits to raw tonemapped scene.
  void setDebugMode(bool on) { m_ubo.pad1 = on ? 1.0f : 0.0f; }

  // Scene targets to read from (ScenePass::hdrColorView / matInfoView).
  // Call after ScenePass::initialize() and whenever the offscreen targets are
  // recreated (resize). Image descriptors of all in-flight sets are repointed.
  void setTargets(VkImageView colorView, VkImageView matView) noexcept {
    m_colorView = colorView;
    m_matView = matView;
    if (m_device != VK_NULL_HANDLE) updateImageDescriptors();
  }
  [[nodiscard]] bool hasTargets() const noexcept {
    return m_colorView != VK_NULL_HANDLE && m_matView != VK_NULL_HANDLE;
  }

  // --- Recording -----------------------------------------------------------
  // Complete recording for one swapchain image: begin render pass ->
  // fullscreen ASCII triangle -> end. The command buffer must NOT already
  // have an active render pass.
  void record(VkCommandBuffer cb, uint32_t imageIndex);

private:
  bool createGlyphAtlas(VulkanContext& ctx);
  void destroyGlyphAtlas();

  bool createDescriptorLayout(VulkanContext& ctx);
  bool createDescriptorSets(VulkanContext& ctx);
  void destroyDescriptorSets();

  bool createRenderPass(VulkanContext& ctx);
  bool createPipeline(VulkanContext& ctx);

  VulkanContext* m_ctx = nullptr;
  VkDevice m_device = VK_NULL_HANDLE;

  uint32_t m_width = 0;
  uint32_t m_height = 0;
  uint32_t m_framesInFlight = 2;

  AsciiUBO m_ubo{};

  // Glyph atlas: 16 columns x 8 rows of 16x16-pixel glyphs, R8_UNORM.
  static constexpr uint32_t kGlyphPx = 16;
  static constexpr uint32_t kAtlasCols = 16;
  static constexpr uint32_t kAtlasRows = 8;
  VkImage m_atlasImage = VK_NULL_HANDLE;
  VkDeviceMemory m_atlasMemory = VK_NULL_HANDLE;
  VkImageView m_atlasView = VK_NULL_HANDLE;
  VkSampler m_atlasSampler = VK_NULL_HANDLE;
  VkSampler m_hdrSampler = VK_NULL_HANDLE;   // linear, for HDR sampling
  VkSampler m_matSampler = VK_NULL_HANDLE;   // nearest, material ids

  VkDescriptorSetLayout m_descriptorLayout = VK_NULL_HANDLE;
  VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
  VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
  std::vector<VkDescriptorSet> m_descriptorSets;   // one per frame in flight
  std::vector<VkBuffer> m_uboBuffers;
  std::vector<VkDeviceMemory> m_uboMemories;
  std::vector<void*> m_uboMapped;

  VkRenderPass m_renderPass = VK_NULL_HANDLE;
  VkPipeline m_pipeline = VK_NULL_HANDLE;
  std::vector<VkFramebuffer> m_framebuffers;      // one per swapchain image

  VkExtent2D m_framebufferExtent{0, 0};

  // Scene targets (set via setTargets).
  VkImageView m_colorView = VK_NULL_HANDLE;
  VkImageView m_matView = VK_NULL_HANDLE;

  // Rewrites the image bindings of every in-flight descriptor set.
  void updateImageDescriptors();
};

} // namespace glyphfall::render
