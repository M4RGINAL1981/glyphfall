// HudOverlay.hpp — Dear ImGui overlay drawn on top of the ASCII pass.
//
// Owns: ImGui context + styles, the SDL3 and Vulkan backend wiring, a
// dedicated overlay render pass (loads the ASCII output, stores back to the
// swapchain, ends in PRESENT_SRC) and one framebuffer per swapchain image.
//
// Per frame the game loop calls: newFrame() after pumping events, then
// beginDraw(cb, imageIndex) / drawHud(data) / endDraw(cb) inside the same
// command buffer, right after the ASCII pass.
#pragma once

#include "render/VulkanContext.hpp"

#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>

#include <cstdint>
#include <vector>

struct SDL_Window;

namespace glyphfall::ui {

// Snapshot of game state the HUD renders each frame.
struct HudData {
  float hp = 100.f;
  float hpMax = 100.f;
  float stamina = 100.f;
  float staminaMax = 100.f;
  float dummyHp = 200.f;
  float dummyHpMax = 200.f;
  const char* stateName = "Idle";
  bool locked = false;
  float fps = 0.f;
  int combo = 0;
};

class HudOverlay {
public:
  HudOverlay() = default;
  ~HudOverlay();
  HudOverlay(const HudOverlay&) = delete;
  HudOverlay& operator=(const HudOverlay&) = delete;

  // Two-phase: context/backend init + render pass + framebuffers.
  bool init(render::VulkanContext& ctx, SDL_Window* window);
  // Call after recreateSwapchain(): rebuilds framebuffers.
  void rebuild(render::VulkanContext& ctx);
  void shutdown();

  void newFrame();
  void processEvent(const SDL_Event& e);

  // Wrap the ImGui draw call in the overlay render pass.
  void beginDraw(VkCommandBuffer cb, uint32_t imageIndex);
  void drawHud(const HudData& d);
  void endDraw(VkCommandBuffer cb);

  bool valid() const { return m_renderPass != VK_NULL_HANDLE; }

private:
  bool createRenderPassAndFramebuffers(render::VulkanContext& ctx);
  void destroyRenderPassAndFramebuffers();

  bool m_inited = false;
  VkDevice m_device = VK_NULL_HANDLE;
  VkExtent2D m_extent{0, 0};
  VkRenderPass m_renderPass = VK_NULL_HANDLE;
  VkDescriptorPool m_descPool = VK_NULL_HANDLE;
  std::vector<VkFramebuffer> m_framebuffers;
};

} // namespace glyphfall::ui
