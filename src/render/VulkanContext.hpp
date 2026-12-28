// VulkanContext.hpp — instance, device, queues, swapchain, command buffers,
// synchronization. Everything the other render modules need, nothing more.
#pragma once

#include <vulkan/vulkan.h>
#include <core/logging/Logger.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace glyphfall::render {

struct VulkanContextConfig {
    const char* appName = "Glyphfall";
    uint32_t apiVersion = VK_API_VERSION_1_2; // safe baseline; probed against device
    bool enableValidation = true;             // requires validation layers if present
    bool requireHDR = false;                  // prefer B10G11R10 swapchain format
};

// RAII handles so destruction ordering is always explicit.
// Note: VkSurfaceKHR is owned by platform::Window and is NOT destroyed here.

class VulkanContext {
public:
    VulkanContext() = default;
    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    // Creates instance + surface (VkSurfaceKHR from caller), picks physical device,
    // creates logical device with graphics+compute+transfer queue families,
    // builds swapchain for the given extent and frameCount images in flight.
    // Two-phase init: SDL_Vulkan_CreateSurface() requires a VkInstance that
    // does not exist yet during full initialize(). Call initializeInstance()
    // first, hand its instance() to the window, then initialize() with the
    // resulting surface. Safe to call initializeInstance() twice.
    bool initializeInstance(const VulkanContextConfig& cfg);

    bool initialize(const VulkanContextConfig& cfg, VkSurfaceKHR surface, uint32_t width, uint32_t height, uint32_t maxFramesInFlight = 2);
    void shutdown();

    [[nodiscard]] bool valid() const noexcept { return m_device != VK_NULL_HANDLE; }
    [[nodiscard]] VkInstance instance() const noexcept { return m_instance; }
    [[nodiscard]] VkPhysicalDevice physicalDevice() const noexcept { return m_physicalDevice; }
    [[nodiscard]] VkDevice device() const noexcept { return m_device; }
    [[nodiscard]] VkSurfaceKHR surface() const noexcept { return m_surface; }
    [[nodiscard]] VkQueue graphicsQueue() const noexcept { return m_graphicsQueue; }
    [[nodiscard]] uint32_t graphicsQueueFamily() const noexcept { return m_graphicsFamily; }
    [[nodiscard]] uint32_t computeQueueFamily() const noexcept { return m_computeFamily; }
    [[nodiscard]] bool computeDistinctFromGraphics() const noexcept { return m_computeFamily != m_graphicsFamily; }
    [[nodiscard]] VkQueue computeQueue() const noexcept { return m_computeQueue; }
    [[nodiscard]] VkSurfaceFormatKHR surfaceFormat() const noexcept { return m_surfaceFormat; }
    [[nodiscard]] VkPresentModeKHR presentMode() const noexcept { return m_presentMode; }
    [[nodiscard]] VkExtent2D swapchainExtent() const noexcept { return m_extent; }
    [[nodiscard]] uint32_t frameCount() const noexcept { return m_framesInFlight; }
    [[nodiscard]] uint32_t swapchainImageCount() const noexcept { return static_cast<uint32_t>(m_swapchainImages.size()); }
    [[nodiscard]] bool hdrSurface() const noexcept { return m_hdrSurface; }

    // Swapchain management. Returns false and keeps the old chain alive on failure.
    bool recreateSwapchain(uint32_t width, uint32_t height);
    [[nodiscard]] VkImageView depthImageView() const noexcept { return m_depthView; }
    [[nodiscard]] VkImage depthImage() const noexcept { return m_depthImage; }
    [[nodiscard]] const std::vector<VkImage>& swapchainImages() const noexcept { return m_swapchainImages; }
    [[nodiscard]] const std::vector<VkImageView>& swapchainImageViews() const noexcept { return m_swapchainImageViews; }
    [[nodiscard]] const std::vector<VkFramebuffer>& swapchainFramebuffers() const noexcept { return m_swapchainFramebuffers; }
    [[nodiscard]] VkSwapchainKHR swapchain() const noexcept { return m_swapchain; }
    [[nodiscard]] uint32_t imageCount() const noexcept { return static_cast<uint32_t>(m_swapchainImages.size()); }

    // Command buffers: one per swapchain image (primary, BEGIN/END encoded by
    // the caller each frame). Also a per-frame fence + image-acquire semaphores.
    [[nodiscard]] const std::vector<VkCommandBuffer>& commandBuffers() const noexcept { return m_commandBuffers; }
    [[nodiscard]] VkFence acquireFence(uint32_t imageIndex) const noexcept { return m_acquireFences[imageIndex]; }
    [[nodiscard]] VkSemaphore imageAvailableSemaphore(uint32_t imageIndex) const noexcept { return m_imageAvailable[imageIndex]; }
    [[nodiscard]] VkSemaphore renderFinishedSemaphore(uint32_t imageIndex) const noexcept { return m_renderFinished[imageIndex]; }
    void resetAcquireFence(uint32_t imageIndex) const;

    // Generic single-shot command buffer allocation + submit with fence wait.
    // Returns false if the queue/submit failed; caller must still free the buffer.
    bool submitOneShot(VkCommandBuffer cb, VkPipelineStageFlags waitStage, VkSemaphore waitSem, uint32_t timeoutNs = 2'000'000'000ull);

    // Command pool for arbitrary (non-swapchain) work, e.g. offscreen passes.
    [[nodiscard]] VkCommandPool commandPool() const noexcept { return m_commandPool; }

    // Per-frame uniform buffer: device-local + host visible, sized like the SSBOs.
    [[nodiscard]] VkBuffer createUbo(VkDeviceSize size);

    // Allocates/begins a primary command buffer from the generic pool.
    VkCommandBuffer beginTransientCommandBuffer(VkCommandBufferUsageFlags usage = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    void endTransientCommandBuffer(VkCommandBuffer cb);
    void freeTransientCommandBuffer(VkCommandBuffer cb);

    [[nodiscard]] const char* formatName(VkFormat fmt) const;

    // Shared descriptor pool (created in initialize, destroyed in shutdown).
    // Passes create their descriptor sets from it; never reset while sets live.
    [[nodiscard]] VkDescriptorPool descriptorPool() const noexcept { return m_descriptorPool; }

    // Picks a memory type index satisfying filter + required properties.
    // Returns UINT32_MAX when none matches.
    uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const;

    // Creates a shader module from SPIR-V code held in memory. Caller owns it.
    VkShaderModule createShaderModule(const std::vector<uint32_t>& spv) const;

    // Loads a .spv file from disk and creates a shader module. Returns
    // VK_NULL_HANDLE (and logs) when the file is missing or invalid.
    VkShaderModule loadShaderModule(const std::string& spvPath) const;

private:
    bool createInstance(const VulkanContextConfig& cfg);
    bool createDescriptorPool();
    bool pickPhysicalDevice();
    bool createLogicalDevice();
    bool buildSwapchain(uint32_t width, uint32_t height);
    void destroySwapchain();
    void createCommandBuffers();
    void createSyncObjects();
    void destroySyncObjects();
    void destroyCommandBuffers();
    bool createDepthResources();
    void destroyDepthResources();
    void buildFramebuffers();

    VkInstance m_instance = VK_NULL_HANDLE;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_graphicsQueue = VK_NULL_HANDLE;
    VkQueue m_computeQueue = VK_NULL_HANDLE;
    uint32_t m_graphicsFamily = UINT32_MAX;
    uint32_t m_computeFamily = UINT32_MAX;

    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> m_swapchainImages;
    std::vector<VkImageView> m_swapchainImageViews;
    std::vector<VkFramebuffer> m_swapchainFramebuffers;
    VkSurfaceFormatKHR m_surfaceFormat{};
    VkPresentModeKHR m_presentMode = VK_PRESENT_MODE_FIFO_KHR;
    VkExtent2D m_extent{0, 0};
    bool m_hdrSurface = false;
    uint32_t m_framesInFlight = 2;

    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;

    std::vector<VkCommandBuffer> m_commandBuffers;
    std::vector<VkFence> m_acquireFences;
    std::vector<VkSemaphore> m_imageAvailable;
    std::vector<VkSemaphore> m_renderFinished;
    VkCommandPool m_commandPool = VK_NULL_HANDLE;

    // Shared depth attachment for the swapchain (recreated with it).
    VkImage m_depthImage = VK_NULL_HANDLE;
    VkDeviceMemory m_depthMemory = VK_NULL_HANDLE;
    VkImageView m_depthView = VK_NULL_HANDLE;

    // Debug messenger backing the validation layer (only when validation is on).
    VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
};

} // namespace glyphfall::render
