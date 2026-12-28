// AsciiPass.cpp — material-aware ASCII presentation pass.
//
// Implements the design in AsciiPass.hpp: consumes the ScenePass HDR color +
// material-id targets, draws a fullscreen triangle that maps each ASCII cell
// to one glyph slot from a CPU-rasterized 16x16 atlas (R8, 16 cols x 8 rows).
// Glyph slots follow the ramps baked into assets/shaders/ascii.frag; the
// rasterizer below produces strokes/dots/rings so every material ramp reads
// as intended (moss = commas/carets/'o'/'s', water = '~' waves, magic = '!'
// '*' 'A' runes, stone/metal = classic density ramp).
//
// The swapchain image is expected to be an sRGB 8-bit format (VulkanContext
// prefers it), so ascii.frag outputs linear-tonemapped color and the driver
// performs the final linear->sRGB encode on store.

#include <cstdlib>
#include "render/AsciiPass.hpp"

#include "core/logging/Logger.hpp"
#include "render/VulkanContext.hpp"

#include <cmath>
#include <cstring>
#include <vector>

namespace glyphfall::render {

namespace {

constexpr const char* kTag = "asciipass";
// Must match the private atlas geometry in AsciiPass.hpp (16px cells, 16x8 slots).
constexpr uint32_t kGlyphPxLocal = 16;
constexpr uint32_t kAtlasColsLocal = 16;
constexpr uint32_t kAtlasRowsLocal = 8;
constexpr uint32_t kAtlasWidth  = kGlyphPxLocal * kAtlasColsLocal; // 256
constexpr uint32_t kAtlasHeight = kGlyphPxLocal * kAtlasRowsLocal; // 128

// --- Tiny 16x16 rasterizer --------------------------------------------------
// Coordinates: x right 0..15, y down 0..15. Strokes are 1-2 px so glyphs stay
// legible when a cell is displayed at 8..16 real pixels.

struct CellRaster {
  static constexpr int N = 16;
  uint8_t px[N][N]{};

  void dot(int x, int y, uint8_t v = 255) {
    if (x >= 0 && x < N && y >= 0 && y < N) px[y][x] = v;
  }
  void dot2(int x, int y, uint8_t v = 255) { // 2x2 blob
    dot(x, y, v); dot(x + 1, y, v); dot(x, y + 1, v); dot(x + 1, y + 1, v);
  }
  void hline(int x0, int x1, int y, uint8_t v = 255) {
    if (x0 > x1) std::swap(x0, x1);
    for (int x = x0; x <= x1; ++x) dot(x, y, v);
  }
  void vline(int x, int y0, int y1, uint8_t v = 255) {
    if (y0 > y1) std::swap(y0, y1);
    for (int y = y0; y <= y1; ++y) dot(x, y, v);
  }
  void line(int x0, int y0, int x1, int y1, uint8_t v = 255) { // Bresenham
    int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
      dot(x0, y0, v);
      if (x0 == x1 && y0 == y1) break;
      int e2 = 2 * err;
      if (e2 >= dy) { err += dy; x0 += sx; }
      if (e2 <= dx) { err += dx; y0 += sy; }
    }
  }
  void ring(int cx, int cy, float r, uint8_t v = 255) {
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < N; ++x) {
        float d = std::hypot(float(x) - cx, float(y) - cy);
        if (std::abs(d - r) < 0.9f) dot(x, y, v);
      }
  }
  void rect(int x0, int y0, int x1, int y1, uint8_t v = 255) {
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) dot(x, y, v);
  }
};

// Rasterizes glyph `slot` into `cell` (16x16). Slot ids are referenced by the
// per-material ramps in ascii.frag; keep the two in sync.
void rasterizeGlyph(int slot, CellRaster& c) {
  switch (slot) {
    case 0:  break;                       // ' ' empty
    case 1:  c.dot2(7, 11); break;       // '.'
    case 2:  c.dot2(6, 10); c.dot(5, 13); break; // ','
    case 3:  c.dot2(7, 4); c.dot2(7, 10); break; // ':'
    case 4:  c.dot2(7, 4); c.dot2(6, 10); c.dot(5, 13); break; // ';'
    case 5:  c.hline(3, 12, 8); break;   // '-'
    case 6:  c.hline(3, 12, 6); c.hline(3, 12, 10); break; // '='
    case 7:  // '~'
      c.line(2, 8, 5, 6); c.line(5, 6, 8, 8); c.line(8, 8, 11, 6); c.line(11, 6, 14, 8);
      break;
    case 8:  c.vline(8, 3, 12); c.hline(3, 12, 8); break;  // '+'
    case 9:  // '#'
      c.vline(6, 3, 12); c.vline(10, 3, 12);
      c.hline(3, 12, 6); c.hline(3, 12, 10);
      break;
    case 10: // '%'
      c.line(3, 12, 12, 3); c.dot2(2, 2); c.dot2(11, 11);
      break;
    case 11: c.ring(8, 8, 6.0f); c.dot2(7, 7); break;      // '@'
    case 12: c.rect(2, 2, 13, 13); break;                  // full block (dense)
    case 13: // '*'
      c.vline(8, 2, 13); c.line(3, 4, 12, 12); c.line(12, 4, 3, 12);
      break;
    case 14: c.ring(8, 9, 3.5f); break;                    // 'o'
    case 15: c.line(4, 4, 11, 11); c.line(11, 4, 4, 11); break; // 'x'
    case 16: // 'A'
      c.line(4, 13, 8, 3); c.line(8, 3, 11, 13); c.hline(6, 10, 9);
      break;
    case 17: c.vline(8, 3, 9); c.dot2(7, 12); break;       // '!'
    case 18: // 'v'
      c.line(4, 3, 7, 12); c.line(7, 12, 11, 3);
      break;
    case 19: // 'E'
      c.vline(4, 3, 13); c.hline(4, 11, 3); c.hline(4, 10, 8); c.hline(4, 11, 13);
      break;
    case 20: // '^'
      c.line(4, 10, 8, 3); c.line(8, 3, 11, 10);
      break;
    case 21: c.line(3, 3, 12, 12); c.line(12, 3, 3, 12); break; // 'X'
    case 22: c.line(11, 3, 4, 12); break;                  // '/'
    case 23: c.line(4, 3, 11, 12); break;                  // '\'
    case 24: // '('
      c.line(9, 2, 5, 6); c.vline(5, 6, 9); c.line(5, 9, 9, 13);
      break;
    case 25: // ')'
      c.line(6, 2, 10, 6); c.vline(10, 6, 9); c.line(10, 9, 6, 13);
      break;
    case 26: // 's' (Z-like, reads as an organic squiggle at cell scale)
      c.hline(5, 11, 4); c.line(11, 4, 5, 11); c.hline(5, 11, 11);
      break;
    case 27: // '&' (two rings + tail)
      c.ring(7, 5, 3.0f); c.ring(9, 10, 3.0f); c.line(11, 12, 13, 13);
      break;
    case 28: c.vline(8, 2, 13); break;                     // '|'
    case 29: // 'H'
      c.vline(4, 3, 13); c.vline(11, 3, 13); c.hline(4, 11, 8);
      break;
    case 30: // 'S' (same family as slot 26)
      c.hline(5, 11, 4); c.line(11, 4, 5, 11); c.hline(5, 11, 11);
      break;
    case 31: c.ring(8, 8, 5.5f); break;                    // 'O'
    default: break; // unused slots stay blank
  }
}

} // namespace

bool AsciiPass::initialize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  if (m_pipeline != VK_NULL_HANDLE) {
    GF_LOG_ERROR(kTag, "AsciiPass::initialize called twice");
    return false;
  }
  m_ctx = &ctx;
  m_device = ctx.device();
  m_width = width;
  m_height = height;
  m_framebufferExtent = {width, height};
  // The fragment shader divides by this — it must track the real extent or
  // every texture coordinate becomes NaN and the screen renders black.
  m_ubo.resolution = {float(width), float(height)};
  // Descriptor sets / UBOs are indexed by swapchain image index, which can
  // exceed frameCount (Vulkan may hand back minImageCount+1 images).
  m_framesInFlight = std::max(ctx.frameCount(), ctx.swapchainImageCount());
  m_framebuffers.assign(m_framesInFlight, VK_NULL_HANDLE);

  GF_LOG_INFO(kTag, "init: %ux%u, %u per-image slots", width, height, m_framesInFlight);

  if (!createGlyphAtlas(ctx)) return false;

  // Samplers: atlas + HDR linear, material ids nearest.
  {
    VkSamplerCreateInfo sc{};
    sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sc.magFilter = VK_FILTER_LINEAR;
    sc.minFilter = VK_FILTER_LINEAR;
    sc.addressModeU = sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = 0.0f; // no mips anywhere
    if (vkCreateSampler(m_device, &sc, nullptr, &m_atlasSampler) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "atlas sampler create failed");
      destroyGlyphAtlas();
      return false;
    }
    sc.addressModeU = sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(m_device, &sc, nullptr, &m_hdrSampler) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "hdr sampler create failed");
      destroyGlyphAtlas();
      return false;
    }
    sc.magFilter = sc.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(m_device, &sc, nullptr, &m_matSampler) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "material sampler create failed");
      destroyGlyphAtlas();
      return false;
    }
  }

  if (!createDescriptorLayout(ctx)) { destroyGlyphAtlas(); return false; }
  if (!createDescriptorSets(ctx)) {
    vkDestroyDescriptorSetLayout(m_device, m_descriptorLayout, nullptr);
    m_descriptorLayout = VK_NULL_HANDLE;
    destroyGlyphAtlas();
    return false;
  }
  if (!createRenderPass(ctx)) { destroyDescriptorSets(); destroyGlyphAtlas(); return false; }
  if (!createPipeline(ctx)) {
    vkDestroyRenderPass(m_device, m_renderPass, nullptr);
    m_renderPass = VK_NULL_HANDLE;
    destroyDescriptorSets();
    destroyGlyphAtlas();
    return false;
  }

  GF_LOG_INFO(kTag, "AsciiPass initialized");
  return true;
}

void AsciiPass::shutdown() {
  if (m_ctx == nullptr) return;
  VkDevice d = m_device;
  if (m_pipeline != VK_NULL_HANDLE) { vkDestroyPipeline(d, m_pipeline, nullptr); m_pipeline = VK_NULL_HANDLE; }
  if (m_renderPass != VK_NULL_HANDLE) { vkDestroyRenderPass(d, m_renderPass, nullptr); m_renderPass = VK_NULL_HANDLE; }
  for (auto fb : m_framebuffers) if (fb) vkDestroyFramebuffer(d, fb, nullptr);
  m_framebuffers.clear();
  destroyDescriptorSets();
  if (m_pipelineLayout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(d, m_pipelineLayout, nullptr); m_pipelineLayout = VK_NULL_HANDLE; }
  if (m_descriptorLayout != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(d, m_descriptorLayout, nullptr); m_descriptorLayout = VK_NULL_HANDLE; }
  if (m_atlasSampler) { vkDestroySampler(d, m_atlasSampler, nullptr); m_atlasSampler = VK_NULL_HANDLE; }
  if (m_hdrSampler) { vkDestroySampler(d, m_hdrSampler, nullptr); m_hdrSampler = VK_NULL_HANDLE; }
  if (m_matSampler) { vkDestroySampler(d, m_matSampler, nullptr); m_matSampler = VK_NULL_HANDLE; }
  destroyGlyphAtlas();
  m_ctx = nullptr;
  m_device = VK_NULL_HANDLE;
}

bool AsciiPass::resize(VulkanContext& ctx, uint32_t width, uint32_t height) {
  m_width = width;
  m_height = height;
  m_framebufferExtent = {width, height};
  m_ubo.resolution = {float(width), float(height)};
  uint32_t want = std::max(ctx.frameCount(), ctx.swapchainImageCount());
  for (auto fb : m_framebuffers) if (fb) vkDestroyFramebuffer(m_device, fb, nullptr);
  m_framebuffers.assign(want, VK_NULL_HANDLE);
  m_framesInFlight = want;
  // UBO/descriptor vectors are sized at init for the max image count; if the
  // new swapchain needs more slots, rebuild the descriptor sets.
  if (want > m_descriptorSets.size()) {
    destroyDescriptorSets();
    if (!createDescriptorSets(ctx)) return false;
  }
  return true;
}

// --- Glyph atlas -----------------------------------------------------------

bool AsciiPass::createGlyphAtlas(VulkanContext& ctx) {
  VkDevice d = m_device;

  std::vector<uint8_t> data(size_t(kAtlasWidth) * kAtlasHeight, 0);
  CellRaster cell;
  for (int slot = 0; slot < kAtlasColsLocal * kAtlasRowsLocal; ++slot) {
    cell = CellRaster{};
    rasterizeGlyph(slot, cell);
    const int col = slot % kAtlasColsLocal;
    const int row = slot / kAtlasColsLocal;
    for (int y = 0; y < kGlyphPxLocal; ++y)
      for (int x = 0; x < kGlyphPxLocal; ++x)
        data[size_t((row * kGlyphPxLocal + y)) * kAtlasWidth + col * kGlyphPxLocal + x] = cell.px[y][x];
  }

  VkImageCreateInfo ici{};
  ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = VK_FORMAT_R8_UNORM;
  ici.extent = {kAtlasWidth, kAtlasHeight, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  if (std::getenv("GF_DUMP_ATLAS")) {
    FILE* f = nullptr;
    if (fopen_s(&f, "glyph_atlas.raw", "wb") == 0 && f) {
      fwrite(data.data(), 1, data.size(), f);
      fclose(f);
      GF_LOG_INFO(kTag, "atlas dumped to glyph_atlas.raw (%zu bytes)", data.size());
    }
  }

  // LINEAR tiling + host-visible memory: the 256x128 R8 atlas is uploaded with
  // a direct memcpy instead of vkCmdCopyBufferToImage. This device/driver
  // combination faults the GPU (nvlddmkm event 153, VK_ERROR_DEVICE_LOST on
  // the next submit) when copying into an OPTIMAL-layout R8 image via a
  // transient one-shot, and the linear path sidesteps it entirely.
  ici.tiling = VK_IMAGE_TILING_LINEAR;
  ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  if (vkCreateImage(d, &ici, nullptr, &m_atlasImage) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "atlas image create failed");
    return false;
  }
  VkMemoryRequirements req{};
  vkGetImageMemoryRequirements(d, m_atlasImage, &req);
  VkMemoryAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = ctx.findMemoryType(
      req.memoryTypeBits,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX ||
      vkAllocateMemory(d, &ai, nullptr, &m_atlasMemory) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "atlas memory alloc failed");
    vkDestroyImage(d, m_atlasImage, nullptr);
    m_atlasImage = VK_NULL_HANDLE;
    return false;
  }
  vkBindImageMemory(d, m_atlasImage, m_atlasMemory, 0);

  VkImageViewCreateInfo iv{};
  iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  iv.image = m_atlasImage;
  iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
  iv.format = VK_FORMAT_R8_UNORM;
  iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(d, &iv, nullptr, &m_atlasView) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "atlas view create failed");
    destroyGlyphAtlas();
    return false;
  }

  // Direct host write into linear image memory, row by row.
  VkImageSubresource subRes{};
  subRes.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  subRes.mipLevel = 0;
  subRes.arrayLayer = 0;
  VkSubresourceLayout layout{};
  vkGetImageSubresourceLayout(d, m_atlasImage, &subRes, &layout);
  void* mapped = nullptr;
  if (vkMapMemory(d, m_atlasMemory, 0, req.size, 0, &mapped) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "atlas memory map failed");
    destroyGlyphAtlas();
    return false;
  }
  for (uint32_t y = 0; y < kAtlasHeight; ++y) {
    uint8_t* row = static_cast<uint8_t*>(mapped) +
                   static_cast<size_t>(layout.rowPitch) * y + layout.offset;
    std::memcpy(row, data.data() + size_t(y) * kAtlasWidth, kAtlasWidth);
  }
  vkUnmapMemory(d, m_atlasMemory);

  // One barrier UNDEFINED -> GENERAL so the shader can sample it.
  VkCommandBuffer cb = ctx.beginTransientCommandBuffer();
  if (cb == VK_NULL_HANDLE) {
    destroyGlyphAtlas();
    return false;
  }
  {
    VkImageMemoryBarrier toGeneral{};
    toGeneral.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    toGeneral.srcAccessMask = 0;
    toGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    toGeneral.image = m_atlasImage;
    toGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toGeneral);
  }
  ctx.endTransientCommandBuffer(cb);
  if (!ctx.submitOneShot(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_NULL_HANDLE)) {
    GF_LOG_ERROR(kTag, "atlas upload submit failed");
    ctx.freeTransientCommandBuffer(cb);
    destroyGlyphAtlas();
    return false;
  }
  ctx.freeTransientCommandBuffer(cb);
  GF_LOG_INFO(kTag, "atlas uploaded via linear-tile memcpy");
  return true;
}

void AsciiPass::destroyGlyphAtlas() {
  if (m_device == VK_NULL_HANDLE) return;
  if (m_atlasView) { vkDestroyImageView(m_device, m_atlasView, nullptr); m_atlasView = VK_NULL_HANDLE; }
  if (m_atlasImage) { vkDestroyImage(m_device, m_atlasImage, nullptr); m_atlasImage = VK_NULL_HANDLE; }
  if (m_atlasMemory) { vkFreeMemory(m_device, m_atlasMemory, nullptr); m_atlasMemory = VK_NULL_HANDLE; }
}

// --- Descriptors ------------------------------------------------------------

bool AsciiPass::createDescriptorLayout(VulkanContext& ctx) {
  (void)ctx;
  VkDescriptorSetLayoutBinding bindings[4]{};
  for (auto& b : bindings) {
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b.descriptorCount = 1;
  }
  bindings[0].binding = 0;
  bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  bindings[1].binding = 1;
  bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bindings[2].binding = 2;
  bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bindings[3].binding = 3;
  bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;

  VkDescriptorSetLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = 4;
  li.pBindings = bindings;
  return vkCreateDescriptorSetLayout(m_device, &li, nullptr, &m_descriptorLayout) == VK_SUCCESS;
}

bool AsciiPass::createDescriptorSets(VulkanContext& ctx) {
  VkDevice d = m_device;

  // Own pool: the shared ctx pool must never be reset while our sets live.
  VkDescriptorPoolSize sizes[4]{};
  sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  sizes[0].descriptorCount = m_framesInFlight;
  sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[1].descriptorCount = m_framesInFlight * 3;
  sizes[2].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; // duplicate guard not needed
  VkDescriptorPoolCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  pi.maxSets = m_framesInFlight;
  pi.poolSizeCount = 2;
  pi.pPoolSizes = sizes;
  if (vkCreateDescriptorPool(d, &pi, nullptr, &m_descriptorPool) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "descriptor pool create failed");
    return false;
  }

  m_descriptorSets.assign(m_framesInFlight, VK_NULL_HANDLE);
  m_uboBuffers.assign(m_framesInFlight, VK_NULL_HANDLE);
  m_uboMemories.assign(m_framesInFlight, VK_NULL_HANDLE);
  m_uboMapped.assign(m_framesInFlight, nullptr);

  for (uint32_t i = 0; i < m_framesInFlight; ++i) {
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = m_descriptorPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_descriptorLayout;
    if (vkAllocateDescriptorSets(d, &ai, &m_descriptorSets[i]) != VK_SUCCESS) return false;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = sizeof(AsciiUBO);
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(d, &bci, nullptr, &m_uboBuffers[i]) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(d, m_uboBuffers[i], &req);
    VkMemoryAllocateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = ctx.findMemoryType(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX ||
        vkAllocateMemory(d, &mi, nullptr, &m_uboMemories[i]) != VK_SUCCESS) return false;
    vkBindBufferMemory(d, m_uboBuffers[i], m_uboMemories[i], 0);
    if (vkMapMemory(d, m_uboMemories[i], 0, sizeof(AsciiUBO), 0, &m_uboMapped[i]) != VK_SUCCESS)
      return false;
  }

  // Pipeline layout (shared by all sets).
  VkPushConstantRange unused{};
  (void)unused;
  VkPipelineLayoutCreateInfo li{};
  li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  li.setLayoutCount = 1;
  li.pSetLayouts = &m_descriptorLayout;
  if (vkCreatePipelineLayout(d, &li, nullptr, &m_pipelineLayout) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "pipeline layout create failed");
    return false;
  }

  updateImageDescriptors();
  return true;
}

void AsciiPass::destroyDescriptorSets() {
  if (m_device == VK_NULL_HANDLE) return;
  for (size_t i = 0; i < m_uboMapped.size(); ++i) {
    if (m_uboMapped[i]) { vkUnmapMemory(m_device, m_uboMemories[i]); m_uboMapped[i] = nullptr; }
    if (m_uboBuffers[i]) { vkDestroyBuffer(m_device, m_uboBuffers[i], nullptr); m_uboBuffers[i] = VK_NULL_HANDLE; }
    if (m_uboMemories[i]) { vkFreeMemory(m_device, m_uboMemories[i], nullptr); m_uboMemories[i] = VK_NULL_HANDLE; }
  }
  m_uboMapped.clear();
  m_uboBuffers.clear();
  m_uboMemories.clear();
  m_descriptorSets.clear();
  if (m_descriptorPool != VK_NULL_HANDLE) {
    vkDestroyDescriptorPool(m_device, m_descriptorPool, nullptr);
    m_descriptorPool = VK_NULL_HANDLE;
  }
}

void AsciiPass::updateImageDescriptors() {
  if (m_device == VK_NULL_HANDLE || m_colorView == VK_NULL_HANDLE || m_matView == VK_NULL_HANDLE)
    return;
  // Four writes per set: 0=UBO, 1=HDR color, 2=material id, 3=glyph atlas.
  const size_t n = m_descriptorSets.size();
  std::vector<VkDescriptorImageInfo> imgs(n * 3);
  std::vector<VkDescriptorBufferInfo> bufs(n);
  std::vector<VkWriteDescriptorSet> writes(n * 4);
  for (size_t i = 0; i < n; ++i) {
    imgs[i * 3 + 0].sampler = m_hdrSampler;
    imgs[i * 3 + 0].imageView = m_colorView;
    imgs[i * 3 + 0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imgs[i * 3 + 1].sampler = m_matSampler;
    imgs[i * 3 + 1].imageView = m_matView;
    imgs[i * 3 + 1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imgs[i * 3 + 2].sampler = m_atlasSampler;
    imgs[i * 3 + 2].imageView = m_atlasView;
    // Atlas lives in GENERAL layout (linear-tile host upload, no transfer).
    imgs[i * 3 + 2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    bufs[i].buffer = m_uboBuffers[i];
    bufs[i].offset = 0;
    bufs[i].range = sizeof(AsciiUBO);

    VkWriteDescriptorSet& w0 = writes[i * 4 + 0]; // UBO
    w0.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w0.dstSet = m_descriptorSets[i];
    w0.dstBinding = 0;
    w0.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w0.descriptorCount = 1;
    w0.pBufferInfo = &bufs[i];

    writes[i * 4 + 1] = w0; // HDR color
    writes[i * 4 + 1].dstBinding = 1;
    writes[i * 4 + 1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i * 4 + 1].pImageInfo = &imgs[i * 3 + 0];

    writes[i * 4 + 2] = w0; // material ids
    writes[i * 4 + 2].dstBinding = 2;
    writes[i * 4 + 2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i * 4 + 2].pImageInfo = &imgs[i * 3 + 1];

    writes[i * 4 + 3] = w0; // glyph atlas
    writes[i * 4 + 3].dstBinding = 3;
    writes[i * 4 + 3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i * 4 + 3].pImageInfo = &imgs[i * 3 + 2];
  }
  vkUpdateDescriptorSets(m_device, uint32_t(writes.size()), writes.data(), 0, nullptr);
}

// --- Render pass / pipeline ---------------------------------------------------

bool AsciiPass::createRenderPass(VulkanContext& ctx) {
  VkAttachmentDescription att{};
  att.format = ctx.surfaceFormat().format;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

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
  dep.srcAccessMask = VK_ACCESS_SHADER_READ_BIT; // ScenePass left targets READ_ONLY
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  VkRenderPassCreateInfo ci{};
  ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  ci.attachmentCount = 1;
  ci.pAttachments = &att;
  ci.subpassCount = 1;
  ci.pSubpasses = &sub;
  ci.dependencyCount = 1;
  ci.pDependencies = &dep;
  if (vkCreateRenderPass(m_device, &ci, nullptr, &m_renderPass) != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "render pass create failed");
    return false;
  }
  return true;
}

bool AsciiPass::createPipeline(VulkanContext& ctx) {
  const char* spvRoot = GLYPHFALL_SHADERS_ROOT "/spv/";
  VkShaderModule vert = ctx.loadShaderModule(std::string(spvRoot) + "ascii.vert.spv");
  VkShaderModule frag = ctx.loadShaderModule(std::string(spvRoot) + "ascii.frag.spv");
  if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
    GF_LOG_ERROR(kTag, "ascii.vert.spv / ascii.frag.spv missing — build shaders first");
    if (vert) vkDestroyShaderModule(m_device, vert, nullptr);
    if (frag) vkDestroyShaderModule(m_device, frag, nullptr);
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

  VkPipelineColorBlendAttachmentState blendAtt{};
  blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                          | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &blendAtt;

  // Viewport/scissor are set per-frame via vkCmdSetViewport/Scissor, so the
  // pipeline must declare them dynamic; with viewportCount=1 and a null
  // pViewports array the NVIDIA driver dereferences it and crashes at
  // vkCreateGraphicsPipelines time (same trap ScenePass documents).
  const VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dynStates;

  VkGraphicsPipelineCreateInfo gi{};
  gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  gi.pDynamicState = &dyn;
  gi.stageCount = 2;
  gi.pStages = stages;
  gi.pVertexInputState = &vi;
  gi.pInputAssemblyState = &ia;
  gi.pViewportState = &vp;
  gi.pRasterizationState = &rs;
  gi.pMultisampleState = &ms;
  gi.pColorBlendState = &cb;
  gi.layout = m_pipelineLayout;
  gi.renderPass = m_renderPass;
  VkResult r = vkCreateGraphicsPipelines(m_device, VK_NULL_HANDLE, 1, &gi, nullptr, &m_pipeline);
  if (r != VK_SUCCESS) GF_LOG_ERROR(kTag, "pipeline create: %d", (int)r);
  vkDestroyShaderModule(m_device, vert, nullptr);
  vkDestroyShaderModule(m_device, frag, nullptr);
  if (r != VK_SUCCESS) {
    GF_LOG_ERROR(kTag, "pipeline create failed: %d", (int)r);
    return false;
  }
  return true;
}

// --- Recording ---------------------------------------------------------------

void AsciiPass::record(VkCommandBuffer cb, uint32_t imageIndex) {
  if (m_pipeline == VK_NULL_HANDLE || m_renderPass == VK_NULL_HANDLE) return;
  if (imageIndex >= m_framebuffers.size()) {
    GF_LOG_ERROR(kTag, "record: imageIndex %u >= slots %zu", imageIndex, m_framebuffers.size());
    return;
  }

  // Push the current uniform state into this image's UBO.
  if (m_uboMapped[imageIndex]) {
    std::memcpy(m_uboMapped[imageIndex], &m_ubo, sizeof(AsciiUBO));
  }

  // Lazy framebuffer creation (swapchain images can appear lazily).
  if (m_framebuffers[imageIndex] == VK_NULL_HANDLE) {
    const auto& views = m_ctx->swapchainImageViews();
    if (imageIndex >= views.size()) return;
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = m_renderPass;
    fi.attachmentCount = 1;
    fi.pAttachments = &views[imageIndex];
    fi.width = m_framebufferExtent.width;
    fi.height = m_framebufferExtent.height;
    fi.layers = 1;
    if (vkCreateFramebuffer(m_device, &fi, nullptr, &m_framebuffers[imageIndex]) != VK_SUCCESS) {
      GF_LOG_ERROR(kTag, "framebuffer create failed for image %u", imageIndex);
      return;
    }
  }

  VkClearValue clear{};
  clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  VkRenderPassBeginInfo rp{};
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rp.renderPass = m_renderPass;
  rp.framebuffer = m_framebuffers[imageIndex];
  rp.renderArea = {{0, 0}, m_framebufferExtent};
  rp.clearValueCount = 1;
  rp.pClearValues = &clear;
  vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

  VkViewport vp{0.0f, 0.0f, float(m_framebufferExtent.width), float(m_framebufferExtent.height), 0.0f, 1.0f};
  vkCmdSetViewport(cb, 0, 1, &vp);
  VkRect2D sc{{0, 0}, m_framebufferExtent};
  vkCmdSetScissor(cb, 0, 1, &sc);

  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout,
                          0, 1, &m_descriptorSets[imageIndex], 0, nullptr);
  vkCmdDraw(cb, 3, 1, 0, 0); // fullscreen triangle from ascii.vert

  vkCmdEndRenderPass(cb);
}

} // namespace glyphfall::render
