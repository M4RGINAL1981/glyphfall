// ScenePass.hpp — HDR offscreen geometry pass for the low-poly world.
//
// Renders every loaded chunk mesh (and dynamic entities) into two offscreen
// targets that the material-aware ASCII pass consumes later:
//   attachment 0: HDR color   (RGBA16F)
//   attachment 1: material id (RGBA8, rgb = packed normal, a = material)
// plus a D32_SFLOAT depth buffer. The pass also provides a provisional blit
// to the swapchain so the smoke test shows something before the ASCII pass
// lands; that blit is replaced (not extended) by the ASCII pass.
//
// Meshes handed to this pass are expected to already be in world space — the
// caller bakes per-prop transforms (position/yaw/scale from ChunkGrid props)
// before calling setStaticMeshes(). scene.vert has no model matrix on
// purpose: the world is static between loads and re-baking is cheap.
#pragma once

#include <assets/MeshData.hpp>
#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace glyphfall::render {

class VulkanContext;

// Matches the SceneUBO layout in scene.vert / scene.frag (std140, 112 bytes).
struct SceneUBO {
  glm::mat4 viewProj{1.0f};
  glm::vec4 cameraPos{0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 lightDir{0.0f, 1.0f, 0.0f, 0.0f};   // xyz = direction TO light
  glm::vec4 lightColor{1.0f, 0.95f, 0.85f, 0.15f}; // rgb intensity, w ambient
  float time{0.0f};
  float pad0 = 0.0f, pad1 = 0.0f, pad2 = 0.0f;
  glm::mat4 mirrorViewProj{1.0f}; // planar-reflection camera matrix
};

class ScenePass {
public:
  ScenePass() = default;
  ~ScenePass() { shutdown(); }

  ScenePass(const ScenePass&) = delete;
  ScenePass& operator=(const ScenePass&) = delete;

  // Creates offscreen targets, render pass, pipeline and per-frame UBOs.
  // width/height should match the swapchain extent.
  bool initialize(VulkanContext& ctx, uint32_t width, uint32_t height);
  void shutdown();

  // Recreates offscreen targets + framebuffer at a new size (swapchain resize).
  bool resize(VulkanContext& ctx, uint32_t width, uint32_t height);

  // --- Uniform state (copied into the per-frame UBO at record time) --------
  void setViewProjection(const glm::mat4& viewProj) { m_ubo.viewProj = viewProj; }
  void setCameraPosition(const glm::vec3& pos) { m_ubo.cameraPos = glm::vec4(pos, 0.0f); }
  void setLight(const glm::vec3& dirToLight, const glm::vec3& color, float ambient) {
    m_ubo.lightDir = glm::vec4(glm::normalize(dirToLight), 0.0f);
    m_ubo.lightColor = glm::vec4(color, ambient);
  }
  void setTime(float t) { m_ubo.time = t; }

  // --- Geometry ------------------------------------------------------------
  // World-space static meshes (tower, ruins, terrain, water...). Baked once.
  void setStaticMeshes(std::vector<assets::Mesh> meshes);
  // Dynamic world-space meshes (player, dummy). Re-uploaded every frame via
  // uploadDynamic(); low-poly counts make the copy cost negligible.
  void setDynamicMeshes(std::vector<assets::Mesh> meshes);
  void uploadDynamic();

  // Planar reflection for water: caller bakes meshes mirrored across the
  // water plane (y -> 2*yWater - y, normals flipped, winding reversed)
  // and hands them here once. The pass renders them from the mirrored
  // camera into half-res targets sampled by the water shader.
  void setReflectionMeshes(std::vector<assets::Mesh> meshes);
  void setMirrorViewProjection(const glm::mat4& m) { m_ubo.mirrorViewProj = m; }
  // Records the mirrored-geometry pass into the half-res reflection targets.
  // Call BEFORE recordScene() for the same frame.
  void recordReflection(VkCommandBuffer cb, uint32_t frameIndex);

  // --- Recording -----------------------------------------------------------
  // Records the offscreen HDR + material pass for the given frame-in-flight.
  void recordScene(VkCommandBuffer cb, uint32_t frameIndex);

  // Fullscreen blit of the HDR offscreen target -> swapchain image.
  // This is the stopgap path until the ASCII compute pass replaces it.
  void blitToSwapchain(VkCommandBuffer cb, uint32_t imageIndex);

  // Views consumed by the material-aware ASCII pass (set 0 bindings).
  [[nodiscard]] VkImageView hdrColorView() const noexcept { return m_hdrColor.view; }
  [[nodiscard]] VkImageView matInfoView() const noexcept { return m_matInfo.view; }

  // DEBUG: copies the HDR target into a host buffer and writes a PPM image.
  // One-shot; creates its own pool/command buffer/fence and blocks until done.
  void dumpHDR(const char* path);

  [[nodiscard]] uint32_t width() const { return m_width; }
  [[nodiscard]] uint32_t height() const { return m_height; }

private:
  struct DrawCall {
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
  };

  struct OffscreenImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
  };

  bool createOffscreenTargets(VulkanContext& ctx);
  void destroyOffscreenTargets(VulkanContext& ctx);
  bool createReflectionTargets(VulkanContext& ctx);
  bool createReflectionFramebuffer(VulkanContext& ctx);
  void destroyReflectionTargets();
  void destroyReflectionGeometry();
  bool uploadReflectionGeometry(VulkanContext& ctx);
  bool updateReflectionDescriptors();
  bool createRenderPass(VulkanContext& ctx);
  bool createPipeline(VulkanContext& ctx);
  bool createDescriptorLayout(VulkanContext& ctx);
  bool createUniformBuffers(VulkanContext& ctx);
  void destroyUniformBuffers();

  // Presentation blit: swapchain-format render pass + fullscreen triangle
  // pipeline sampling the HDR target through a combined image sampler.
  bool createBlitResources(VulkanContext& ctx);
  void destroyBlitResources();
  // Swapchain framebuffers were created with a NULL render pass placeholder;
  // each swapchain image gets its own framebuffer against the blit pass.
  VkFramebuffer getOrCreateBlitFramebuffer(VulkanContext& ctx, uint32_t imageIndex);

  // Interleaves a CPU mesh into the shared frame geometry (verts + indices).
  void bakeMeshes(const std::vector<assets::Mesh>& meshes,
                  std::vector<uint8_t>& outVerts, std::vector<uint32_t>& outIndices,
                  std::vector<DrawCall>& outDraws) const;
  // (Re)creates the device-local vertex/index buffers if the size grew.
  bool ensureGeometryBuffers(VulkanContext& ctx, VkDeviceSize vertBytes, VkDeviceSize idxBytes);
  void destroyGeometryBuffers();

  VulkanContext* m_ctx = nullptr;
  VkDevice m_device = VK_NULL_HANDLE;

  uint32_t m_width = 0;
  uint32_t m_height = 0;
  uint32_t m_framesInFlight = 2;

  SceneUBO m_ubo{};

  OffscreenImage m_hdrColor;   // RGBA16F
  OffscreenImage m_matInfo;    // RGBA8_UNORM
  OffscreenImage m_depth;      // D32_SFLOAT

  // Half-res planar reflection targets (water).
  OffscreenImage m_reflColor;  // RGBA16F
  OffscreenImage m_reflMatInfo;// RGBA8_UNORM
  OffscreenImage m_reflDepth;  // D32_SFLOAT
  VkFramebuffer m_reflFramebuffer = VK_NULL_HANDLE;
  VkSampler m_reflSampler = VK_NULL_HANDLE;
  uint32_t m_reflWidth = 0;
  uint32_t m_reflHeight = 0;
  std::vector<VkBuffer> m_reflUboBuffers;
  std::vector<VkDeviceMemory> m_reflUboMemories;
  std::vector<void*> m_reflUboMapped;
  std::vector<VkDescriptorSet> m_reflDescriptorSets;

  // Baked mirrored geometry + device-local buffers (uploaded once).
  std::vector<uint8_t> m_reflVerts;
  std::vector<uint32_t> m_reflIndices;
  std::vector<DrawCall> m_reflDraws;
  VkBuffer m_reflVertexBuffer = VK_NULL_HANDLE;
  VkBuffer m_reflIndexBuffer = VK_NULL_HANDLE;
  VkDeviceMemory m_reflVertexMemory = VK_NULL_HANDLE;
  VkDeviceMemory m_reflIndexMemory = VK_NULL_HANDLE;
  VkRenderPass m_renderPass = VK_NULL_HANDLE;
  VkFramebuffer m_framebuffer = VK_NULL_HANDLE;

  VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_descriptorLayout = VK_NULL_HANDLE;
  VkPipeline m_pipeline = VK_NULL_HANDLE;

  std::vector<VkBuffer> m_uboBuffers;
  std::vector<VkDeviceMemory> m_uboMemories;
  std::vector<void*> m_uboMapped;
  std::vector<VkDescriptorSet> m_descriptorSets;

  // Presentation blit state.
  VkRenderPass m_blitRenderPass = VK_NULL_HANDLE;
  VkPipeline m_blitPipeline = VK_NULL_HANDLE;
  VkPipelineLayout m_blitPipelineLayout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_blitDescriptorLayout = VK_NULL_HANDLE;
  VkSampler m_blitSampler = VK_NULL_HANDLE;
  std::vector<VkDescriptorSet> m_blitDescriptorSets; // one per swapchain image
  std::vector<VkFramebuffer> m_blitFramebuffers;     // one per swapchain image
  VkExtent2D m_blitExtent{0, 0};

  // CPU-side baked frame geometry (interleaved 36-byte vertices).
  std::vector<uint8_t> m_staticVerts;
  std::vector<uint32_t> m_staticIndices;
  std::vector<DrawCall> m_staticDraws;

  std::vector<uint8_t> m_dynamicVerts;
  std::vector<uint32_t> m_dynamicIndices;
  std::vector<DrawCall> m_dynamicDraws;

  // Assembled frame for the current upload (static + dynamic merged).
  std::vector<uint8_t> m_frameVerts;
  std::vector<uint32_t> m_frameIndices;
  std::vector<DrawCall> m_frameDraws;

  // CPU-side draw list kept for diagnostics / future passes.
  std::vector<DrawCall> m_drawCalls;

  // Device-local GPU geometry (rebuilt each frame from static + dynamic).
  VkBuffer m_vertexBuffer = VK_NULL_HANDLE;
  VkDeviceMemory m_vertexMemory = VK_NULL_HANDLE;
  VkBuffer m_indexBuffer = VK_NULL_HANDLE;
  VkDeviceMemory m_indexMemory = VK_NULL_HANDLE;
  VkDeviceSize m_vertexCapacity = 0;
  VkDeviceSize m_indexCapacity = 0;

  // Staging buffer reused for the per-frame geometry upload.
  VkBuffer m_stagingBuffer = VK_NULL_HANDLE;
  VkDeviceMemory m_stagingMemory = VK_NULL_HANDLE;
  void* m_stagingMapped = nullptr;
  VkDeviceSize m_stagingCapacity = 0;
};

} // namespace glyphfall::render
