// HudOverlay.cpp — see header. ImGui 1.93: pipeline info lives in
// ImGui_ImplVulkan_InitInfo::PipelineInfoMain (RenderPass/Subpass fields).
#include "ui/HudOverlay.hpp"

#include "core/logging/Logger.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"

#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstdio>

namespace glyphfall::ui {

namespace {

void CheckVk(VkResult r) {
  if (r != VK_SUCCESS)
    GF_LOG_ERROR("ui", "Vulkan: %d", static_cast<int>(r));
}

constexpr uint32_t kDescPoolSize = 16000;

} // namespace

HudOverlay::~HudOverlay() { shutdown(); }

bool HudOverlay::init(render::VulkanContext& ctx, SDL_Window* window) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr; // no imgui.ini next to the exe
  io.ConfigFlags |= ImGuiConfigFlags_NoMouse; // game owns the mouse; HUD is passive
  ImGui::StyleColorsDark();
  ImGuiStyle& st = ImGui::GetStyle();
  st.WindowRounding = 4.0f;
  st.Colors[ImGuiCol_WindowBg] = ImVec4(0.04f, 0.04f, 0.06f, 0.72f);

  // Default font has no Cyrillic; add Segoe UI with the Cyrillic ranges so
  // Russian HUD labels render.
  ImFontConfig fc;
  fc.SizePixels = 16.0f;
  static const ImWchar kCyrillic[] = {0x0400, 0x04FF, 0x0500, 0x052F, 0};
  io.Fonts->AddFontDefault();
  io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 16.0f, &fc, kCyrillic);

  if (!ImGui_ImplSDL3_InitForVulkan(window)) {
    GF_LOG_ERROR("ui", "ImGui_ImplSDL3_InitForVulkan failed");
    return false;
  }

  VkDescriptorPoolSize sizes[3] = {};
  sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[0].descriptorCount = kDescPoolSize;
  sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
  sizes[1].descriptorCount = 1024;
  sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
  sizes[2].descriptorCount = 1024;
  VkDescriptorPoolCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  pi.poolSizeCount = 3;
  pi.pPoolSizes = sizes;
  pi.maxSets = 4096;
  if (vkCreateDescriptorPool(ctx.device(), &pi, nullptr, &m_descPool) != VK_SUCCESS) {
    GF_LOG_ERROR("ui", "descriptor pool create failed");
    return false;
  }

  m_device = ctx.device();
  ImGui_ImplVulkan_InitInfo ii{};
  ii.ApiVersion = VK_API_VERSION_1_2;
  ii.Instance = ctx.instance();
  ii.PhysicalDevice = ctx.physicalDevice();
  ii.Device = ctx.device();
  ii.QueueFamily = ctx.graphicsQueueFamily();
  ii.Queue = ctx.graphicsQueue();
  ii.DescriptorPool = m_descPool;
  ii.MinImageCount = 2;
  ii.ImageCount = ctx.imageCount();
  ii.CheckVkResultFn = CheckVk;
  // PipelineInfoMain.RenderPass/Subpass are filled after our render pass
  // exists; set them right before Init().
  m_extent = ctx.swapchainExtent();
  m_inited = createRenderPassAndFramebuffers(ctx);
  if (!m_inited) return false;
  ii.PipelineInfoMain.RenderPass = m_renderPass;
  ii.PipelineInfoMain.Subpass = 0;
  ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
  if (!ImGui_ImplVulkan_Init(&ii)) {
    GF_LOG_ERROR("ui", "ImGui_ImplVulkan_Init failed");
    return false;
  }
  // ImGui 1.93 uploads the font atlas lazily inside NewFrame/Render.
  GF_LOG_INFO("ui", "HUD overlay initialized (ImGui %s)", ImGui::GetVersion());
  return true;
}

bool HudOverlay::createRenderPassAndFramebuffers(render::VulkanContext& ctx) {
  // Loads whatever the ASCII pass stored, draws the HUD over it, stores
  // back and hands the image to present.
  VkAttachmentDescription att{};
  att.format = ctx.surfaceFormat().format;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

  VkAttachmentReference ref{};
  ref.attachment = 0;
  ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;

  VkRenderPassCreateInfo ci{};
  ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  ci.attachmentCount = 1;
  ci.pAttachments = &att;
  ci.subpassCount = 1;
  ci.pSubpasses = &sub;
  if (vkCreateRenderPass(ctx.device(), &ci, nullptr, &m_renderPass) != VK_SUCCESS) {
    GF_LOG_ERROR("ui", "overlay render pass create failed");
    return false;
  }

  m_framebuffers.resize(ctx.imageCount(), VK_NULL_HANDLE);
  for (uint32_t i = 0; i < ctx.imageCount(); ++i) {
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = m_renderPass;
    fi.attachmentCount = 1;
    fi.pAttachments = &ctx.swapchainImageViews()[i];
    fi.width = ctx.swapchainExtent().width;
    fi.height = ctx.swapchainExtent().height;
    m_extent = ctx.swapchainExtent();
    fi.layers = 1;
    if (vkCreateFramebuffer(ctx.device(), &fi, nullptr, &m_framebuffers[i]) != VK_SUCCESS) {
      GF_LOG_ERROR("ui", "overlay framebuffer create failed");
      return false;
    }
  }
  return true;
}

void HudOverlay::destroyRenderPassAndFramebuffers() {
  for (VkFramebuffer fb : m_framebuffers)
    if (fb) vkDestroyFramebuffer(m_device, fb, nullptr);
  m_framebuffers.clear();
  if (m_renderPass) {
    vkDestroyRenderPass(m_device, m_renderPass, nullptr);
    m_renderPass = VK_NULL_HANDLE;
  }
}

void HudOverlay::rebuild(render::VulkanContext& ctx) {
  if (!m_inited) return;
  ImGui_ImplVulkan_Shutdown(); // releases device resources tied to old images
  destroyRenderPassAndFramebuffers();
  m_inited = createRenderPassAndFramebuffers(ctx);
  if (!m_inited) return;
  ImGui_ImplVulkan_InitInfo ii{};
  ii.ApiVersion = VK_API_VERSION_1_2;
  ii.Instance = ctx.instance();
  ii.PhysicalDevice = ctx.physicalDevice();
  ii.Device = ctx.device();
  ii.QueueFamily = ctx.graphicsQueueFamily();
  ii.Queue = ctx.graphicsQueue();
  ii.DescriptorPool = m_descPool;
  ii.MinImageCount = 2;
  ii.ImageCount = ctx.imageCount();
  ii.CheckVkResultFn = CheckVk;
  ii.PipelineInfoMain.RenderPass = m_renderPass;
  ii.PipelineInfoMain.Subpass = 0;
  ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
  if (!ImGui_ImplVulkan_Init(&ii)) {
    GF_LOG_ERROR("ui", "HUD re-init failed");
    m_inited = false;
    return;
  }
}

void HudOverlay::shutdown() {
  if (!m_inited) return;
  ImGui_ImplVulkan_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  destroyRenderPassAndFramebuffers();
  if (m_descPool) {
    vkDestroyDescriptorPool(m_device, m_descPool, nullptr);
    m_descPool = VK_NULL_HANDLE;
  }
  m_inited = false;
}

void HudOverlay::newFrame() {
  if (!m_inited) return;
  ImGui_ImplSDL3_NewFrame();
  ImGui_ImplVulkan_NewFrame();
  ImGui::NewFrame();
}

void HudOverlay::processEvent(const SDL_Event& e) {
  if (m_inited) ImGui_ImplSDL3_ProcessEvent(&e);
}

void HudOverlay::beginDraw(VkCommandBuffer cb, uint32_t imageIndex) {
  if (!m_inited || !m_framebuffers[imageIndex]) return;
  VkRenderPassBeginInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rp.renderPass = m_renderPass;
  rp.framebuffer = m_framebuffers[imageIndex];
  rp.renderArea.offset = {0, 0};
  rp.renderArea.extent = m_extent;
  vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
}

void HudOverlay::drawHud(const HudData& d) {
  if (!m_inited) return;
  ImGuiIO& io = ImGui::GetIO();

  // --- Bottom-left: player vitals ----------------------------------------
  // Manual draw-list rendering: the HUD is fully passive (no input).
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  const ImVec2 base(16.f, io.DisplaySize.y - 150.f);
  const float barW = 260.f, barH = 14.f;
  const auto P = [&](float x, float y) { return ImVec2(base.x + x, base.y + y); };

  auto bar = [&](float y, float cur, float maxV, ImU32 col, const char* label) {
    dl->AddRectFilled(P(0, y), P(barW, y + barH), IM_COL32(0, 0, 0, 160), 3.0f);
    const float f = maxV > 0.f ? std::clamp(cur / maxV, 0.f, 1.f) : 0.f;
    dl->AddRectFilled(P(2, y + 2), P(2 + (barW - 4) * f, y + barH - 2), col, 2.0f);
    dl->AddText(P(6, y + 1), IM_COL32(255, 255, 255, 220), label);
  };

  bar(0, d.hp, d.hpMax, IM_COL32(178, 34, 34, 235), "HP");
  bar(20, d.stamina, d.staminaMax, IM_COL32(46, 139, 87, 235), "Stamina");

  char buf[128];
  std::snprintf(buf, sizeof(buf), "State: %s%s   FPS: %.0f", d.stateName,
                d.locked ? "   [LOCK]" : "", d.fps);
  dl->AddText(P(0, 42), IM_COL32(210, 210, 220, 230), buf);

  // --- Top-right: dummy health -------------------------------------------
  if (d.dummyHpMax > 0.f) {
    const ImVec2 tp(io.DisplaySize.x - 236.f, 16.f);
    const ImVec2 tp2(tp.x + 220.f, tp.y + 12.f);
    dl->AddRectFilled(tp, tp2, IM_COL32(0, 0, 0, 160), 3.0f);
    const float f = std::clamp(d.dummyHp / d.dummyHpMax, 0.f, 1.f);
    dl->AddRectFilled(ImVec2(tp.x + 2, tp.y + 2), ImVec2(tp.x + 2 + 216 * f, tp.y + 10),
                      IM_COL32(140, 100, 40, 235), 2.0f);
    dl->AddText(ImVec2(tp.x + 6, tp.y), IM_COL32(255, 255, 255, 220), "Dummy");
  }

  ImGui::Render();
}

void HudOverlay::endDraw(VkCommandBuffer cb) {
  if (!m_inited) return;
  vkCmdEndRenderPass(cb);
}

} // namespace glyphfall::ui
