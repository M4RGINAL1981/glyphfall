// VulkanContext.cpp — instance/device/swapchain bootstrap for Glyphfall.
// Logging is printf-style with a tag (see core/logging/Logger.hpp).
// NOTE: the bundled Vulkan headers are a trimmed core set: no B10G11R10 and no
// VK_COLOR_SPACE_EXTENDED_RANGE_BTM709_YUV, so HDR candidates are limited to
// A2B10G10R10_UNORM_PACK32 / R9G9B9E5 and the offscreen HDR target uses
// R16G16B16A16_SFLOAT (see ScenePass).
#include "render/VulkanContext.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <set>

namespace glyphfall::render {
namespace {

constexpr const char* kTag = "Vulkan";

struct SwapchainSupport {
    VkSurfaceCapabilitiesKHR capabilities{};
    std::vector<VkSurfaceFormatKHR> formats;
    std::vector<VkPresentModeKHR> presentModes;
};

SwapchainSupport querySupport(VkPhysicalDevice dev, VkSurfaceKHR surface) {
    SwapchainSupport s;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev, surface, &s.capabilities);
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface, &count, nullptr);
    if (count > 0) {
        s.formats.resize(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface, &count, s.formats.data());
    }
    count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface, &count, nullptr);
    if (count > 0) {
        s.presentModes.resize(count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface, &count, s.presentModes.data());
    }
    return s;
}

const char* deviceTypeName(VkPhysicalDeviceType t) {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "Integrated";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "Discrete";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "Virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "CPU";
        default:                                     return "Other";
    }
}

} // namespace

VulkanContext::~VulkanContext() { shutdown(); }

bool VulkanContext::initializeInstance(const VulkanContextConfig& cfg) {
    if (m_instance) return true;
    if (!createInstance(cfg)) { GF_LOG_ERROR(kTag, "instance creation failed"); return false; }
    return true;
}

bool VulkanContext::initialize(const VulkanContextConfig& cfg, VkSurfaceKHR surface,
                               uint32_t width, uint32_t height, uint32_t maxFramesInFlight) {
    shutdown();
    m_surface = surface;
    m_framesInFlight = std::clamp(maxFramesInFlight, 1u, 3u);

    // Reuse an instance created via initializeInstance() (two-phase init).
    if (!m_instance) {
        if (!createInstance(cfg)) { GF_LOG_ERROR(kTag, "instance creation failed"); return false; }
    }
    if (!pickPhysicalDevice()) { GF_LOG_ERROR(kTag, "no suitable physical device"); return false; }
    if (!createLogicalDevice()) { GF_LOG_ERROR(kTag, "logical device creation failed"); return false; }
    if (!buildSwapchain(width, height)) { GF_LOG_ERROR(kTag, "swapchain creation failed"); return false; }
    createCommandBuffers();
    createSyncObjects();
    if (!createDescriptorPool()) { GF_LOG_ERROR(kTag, "descriptor pool creation failed"); return false; }

    GF_LOG_INFO(kTag, "context ready (%u images in flight, HDR surface: %s)",
                m_framesInFlight, m_hdrSurface ? "yes" : "no");
    return true;
}

void VulkanContext::shutdown() {
    if (!m_device) return;
    vkDeviceWaitIdle(m_device);
    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    destroySyncObjects();
    destroyCommandBuffers();
    destroySwapchain();
    if (m_debugMessenger != VK_NULL_HANDLE) {
        auto fn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (fn) fn(m_instance, m_debugMessenger, nullptr);
        m_debugMessenger = VK_NULL_HANDLE;
    }
    if (m_device) { vkDestroyDevice(m_device, nullptr); m_device = VK_NULL_HANDLE; }
    if (m_instance) { vkDestroyInstance(m_instance, nullptr); m_instance = VK_NULL_HANDLE; }
    m_physicalDevice = VK_NULL_HANDLE;
    GF_LOG_INFO(kTag, "context shut down");
}

bool VulkanContext::createDescriptorPool() {
    // Generous, fixed sizes: enough for every pass in the vertical slice
    // (scene UBO, ASCII UBO + atlas sampler, HUD, effects) across all sets.
    // Scene: 2 sets/frame (main + reflection mirror, UBO + CIS each);
    // Bloom: 3 stages/frame (CIS + storage chain). Sized with headroom.
    std::array<VkDescriptorPoolSize, 5> sizes{};
    sizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 128};
    sizes[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 128};
    sizes[2] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64};
    sizes[3] = {VK_DESCRIPTOR_TYPE_SAMPLER, 64};
    sizes[4] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32};

    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pi.maxSets = 128;
    pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pi.pPoolSizes = sizes.data();
    if (vkCreateDescriptorPool(m_device, &pi, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        GF_LOG_ERROR(kTag, "vkCreateDescriptorPool failed");
        return false;
    }
    return true;
}

uint32_t VulkanContext::findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

VkShaderModule VulkanContext::createShaderModule(const std::vector<uint32_t>& spv) const {
    if (spv.empty()) { GF_LOG_ERROR(kTag, "empty SPIR-V code"); return VK_NULL_HANDLE; }
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = spv.size() * sizeof(uint32_t);
    ci.pCode = spv.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(m_device, &ci, nullptr, &module) != VK_SUCCESS) {
        GF_LOG_ERROR(kTag, "vkCreateShaderModule failed");
        return VK_NULL_HANDLE;
    }
    return module;
}

VkShaderModule VulkanContext::loadShaderModule(const std::string& spvPath) const {
    std::ifstream file(spvPath, std::ios::ate | std::ios::binary);
    if (!file.is_open()) {
        GF_LOG_ERROR(kTag, "cannot open shader file: %s", spvPath.c_str());
        return VK_NULL_HANDLE;
    }
    const std::streamoff size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        GF_LOG_ERROR(kTag, "invalid SPIR-V size for %s", spvPath.c_str());
        return VK_NULL_HANDLE;
    }
    std::vector<uint32_t> code(static_cast<size_t>(size) / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), size);
    if (!file) {
        GF_LOG_ERROR(kTag, "read failed for %s", spvPath.c_str());
        return VK_NULL_HANDLE;
    }
    return createShaderModule(code);
}

bool VulkanContext::createInstance(const VulkanContextConfig& cfg) {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = cfg.appName;
    app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName = "Glyphfall";
    app.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app.apiVersion = cfg.apiVersion;

    std::vector<const char*> extensions;
    extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
#ifdef _WIN32
    extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#else
    extensions.push_back(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
    extensions.push_back(VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#endif

    uint32_t extCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data());
    auto have = [&](const char* name) {
        return std::any_of(exts.begin(), exts.end(),
                           [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
    };
    for (const char* e : extensions) {
        if (!have(e)) { GF_LOG_WARN(kTag, "requested extension %s not available", e); }
    }

    if (cfg.enableValidation && have(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();

    if (vkCreateInstance(&ci, nullptr, &m_instance) != VK_SUCCESS) return false;
    GF_LOG_INFO(kTag, "instance created");

    if (cfg.enableValidation && have(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        auto fn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
        if (fn) {
            VkDebugUtilsMessengerCreateInfoEXT mi{};
            mi.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mi.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT,
                                    VkDebugUtilsMessageTypeFlagsEXT,
                                    const VkDebugUtilsMessengerCallbackDataEXT* data, void*) -> VkBool32 {
                GF_LOG_WARN(kTag, "[validation] %s", data->pMessage ? data->pMessage : "(null)");
                return VK_FALSE;
            };
            if (fn(m_instance, &mi, nullptr, &m_debugMessenger) == VK_SUCCESS) {
                GF_LOG_INFO(kTag, "validation layer enabled");
            }
        }
    }
    return true;
}

bool VulkanContext::pickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
    if (count == 0) return false;
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

    VkPhysicalDevice best = VK_NULL_HANDLE;
    int bestScore = -1;
    std::string bestName;

    for (VkPhysicalDevice dev : devices) {
        auto support = querySupport(dev, m_surface);
        if (support.formats.empty() || support.presentModes.empty()) continue;

        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(dev, &props);

        uint32_t queues = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &queues, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(queues);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &queues, qprops.data());

        bool gfx = false, present = false;
        for (uint32_t i = 0; i < queues; ++i) {
            if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) gfx = true;
            VkBool32 ok = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, m_surface, &ok);
            if (ok) present = true;
        }
        if (!gfx || !present) continue;

        int score = 0;
        switch (props.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: score += 1000; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: score += 500; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: score += 300; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU: score += 100; break;
            default: break;
        }
        if (props.apiVersion >= VK_API_VERSION_1_2) score += 50;

        if (score > bestScore) { bestScore = score; best = dev; bestName = props.deviceName; }
    }

    if (best == VK_NULL_HANDLE) return false;
    m_physicalDevice = best;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(best, &props);
    GF_LOG_INFO(kTag, "picked '%s' (%s, api %u.%u.%u)", props.deviceName,
                deviceTypeName(props.deviceType),
                VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
                VK_VERSION_PATCH(props.apiVersion));
    return true;
}

bool VulkanContext::createLogicalDevice() {
    uint32_t queues = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &queues, nullptr);
    std::vector<VkQueueFamilyProperties> qprops(queues);
    vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &queues, qprops.data());

    int32_t gfxFamily = -1, computeFamily = -1;
    for (uint32_t i = 0; i < queues; ++i) {
        if (gfxFamily < 0 && (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            VkBool32 ok = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(m_physicalDevice, i, m_surface, &ok);
            if (ok) gfxFamily = static_cast<int32_t>(i);
        }
        if (computeFamily < 0 && (qprops[i].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            !(qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            computeFamily = static_cast<int32_t>(i);
        }
    }
    if (gfxFamily < 0) { GF_LOG_ERROR(kTag, "no queue family with graphics+present"); return false; }
    if (computeFamily < 0) computeFamily = gfxFamily; // share the graphics queue

    std::vector<VkDeviceQueueCreateInfo> queueInfos;
    std::set<int32_t> families{gfxFamily, computeFamily};
    float priority = 1.0f;
    for (int32_t f : families) {
        VkDeviceQueueCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = static_cast<uint32_t>(f);
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        queueInfos.push_back(qi);
    }

    VkPhysicalDeviceFeatures features{};
    features.vertexPipelineStoresAndAtomics = VK_TRUE;

    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.features = features;

    const char* deviceExtensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    VkDeviceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    ci.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
    ci.pQueueCreateInfos = queueInfos.data();
    ci.pEnabledFeatures = &features;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = deviceExtensions;
    ci.pNext = &features2;

    if (vkCreateDevice(m_physicalDevice, &ci, nullptr, &m_device) != VK_SUCCESS) return false;

    vkGetDeviceQueue(m_device, static_cast<uint32_t>(gfxFamily), 0, &m_graphicsQueue);
    vkGetDeviceQueue(m_device, static_cast<uint32_t>(computeFamily), 0, &m_computeQueue);
    m_graphicsFamily = static_cast<uint32_t>(gfxFamily);
    m_computeFamily = static_cast<uint32_t>(computeFamily);

    GF_LOG_INFO(kTag, "logical device created (gfx family %u, compute family %u%s)",
                m_graphicsFamily, m_computeFamily,
                m_computeFamily == m_graphicsFamily ? " (shared)" : "");
    return true;
}

bool VulkanContext::buildSwapchain(uint32_t width, uint32_t height) {
    auto support = querySupport(m_physicalDevice, m_surface);
    if (support.formats.empty() || support.presentModes.empty()) return false;

    // Format: prefer an sRGB 8-bit surface. The HDR work happens offscreen
    // (RGBA16F in ScenePass); the ASCII pass tonemaps to linear and lets the
    // driver encode sRGB on store. A 10-bit UNORM surface would skip that
    // encode and wash the image out, so it is only a last resort.
    VkSurfaceFormatKHR chosen{};
    bool found = false;
    for (const auto& f : support.formats) {
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) {
            chosen = f; found = true; break;
        }
    }
    if (!found) {
        for (const auto& f : support.formats) {
            if (f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f.format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) {
                chosen = f; found = true; m_hdrSurface = true; break;
            }
        }
    }
    if (!found) chosen = support.formats[0];
    m_surfaceFormat = chosen;

    // Present mode: MAILBOX if available (low latency), else FIFO.
    m_presentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (auto pm : support.presentModes) {
        if (pm == VK_PRESENT_MODE_MAILBOX_KHR) { m_presentMode = pm; break; }
    }

    VkExtent2D extent{};
    if (support.capabilities.currentExtent.width != UINT32_MAX) {
        extent = support.capabilities.currentExtent;
    } else {
        extent.width = std::clamp(width, support.capabilities.minImageExtent.width,
                                  support.capabilities.maxImageExtent.width);
        extent.height = std::clamp(height, support.capabilities.minImageExtent.height,
                                   support.capabilities.maxImageExtent.height);
    }
    m_extent = extent;

    uint32_t imageCount = support.capabilities.minImageCount + 1;
    if (support.capabilities.maxImageCount > 0 && imageCount > support.capabilities.maxImageCount) {
        imageCount = support.capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR si{};
    si.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    si.surface = m_surface;
    si.minImageCount = imageCount;
    si.imageFormat = m_surfaceFormat.format;
    si.imageColorSpace = m_surfaceFormat.colorSpace;
    si.imageExtent = m_extent;
    si.imageArrayLayers = 1;
    si.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    std::array<uint32_t, 2> families = { m_graphicsFamily, m_computeFamily };
    if (m_graphicsFamily != m_computeFamily) {
        si.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        si.queueFamilyIndexCount = 2;
        si.pQueueFamilyIndices = families.data();
    } else {
        si.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    si.preTransform = support.capabilities.currentTransform;
    si.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    si.presentMode = m_presentMode;
    si.clipped = VK_TRUE;
    si.oldSwapchain = VK_NULL_HANDLE;

    if (vkCreateSwapchainKHR(m_device, &si, nullptr, &m_swapchain) != VK_SUCCESS) return false;

    uint32_t actual = 0;
    vkGetSwapchainImagesKHR(m_device, m_swapchain, &actual, nullptr);
    m_swapchainImages.resize(actual);
    vkGetSwapchainImagesKHR(m_device, m_swapchain, &actual, m_swapchainImages.data());

    m_swapchainImageViews.resize(actual, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < actual; ++i) {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = m_swapchainImages[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = m_surfaceFormat.format;
        vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        if (vkCreateImageView(m_device, &vi, nullptr, &m_swapchainImageViews[i]) != VK_SUCCESS) return false;
    }

    if (!createDepthResources()) return false;
    buildFramebuffers();

    GF_LOG_INFO(kTag, "swapchain %ux%u, %u images, format=%s, present=%u",
                extent.width, extent.height, actual, formatName(m_surfaceFormat.format),
                static_cast<uint32_t>(m_presentMode));
    return true;
}

bool VulkanContext::recreateSwapchain(uint32_t width, uint32_t height) {
    // Zero extent means the window is minimized; nothing to do.
    if (width == 0 || height == 0) return true;
    vkDeviceWaitIdle(m_device);
    uint32_t oldCount = static_cast<uint32_t>(m_swapchainImages.size());
    destroySyncObjects();
    destroyCommandBuffers();
    destroySwapchain();
    if (!buildSwapchain(width, height)) return false;
    createCommandBuffers();
    createSyncObjects();
    GF_LOG_INFO(kTag, "swapchain recreated (%u images, was %u)",
                static_cast<uint32_t>(m_swapchainImages.size()), oldCount);
    return true;
}

void VulkanContext::destroySwapchain() {
    for (auto fb : m_swapchainFramebuffers) vkDestroyFramebuffer(m_device, fb, nullptr);
    m_swapchainFramebuffers.clear();
    for (auto v : m_swapchainImageViews) if (v) vkDestroyImageView(m_device, v, nullptr);
    m_swapchainImageViews.clear();
    m_swapchainImages.clear();
    destroyDepthResources();
    if (m_swapchain) { vkDestroySwapchainKHR(m_device, m_swapchain, nullptr); m_swapchain = VK_NULL_HANDLE; }
}

void VulkanContext::destroyDepthResources() {
    if (m_depthView) { vkDestroyImageView(m_device, m_depthView, nullptr); m_depthView = VK_NULL_HANDLE; }
    if (m_depthImage) { vkDestroyImage(m_device, m_depthImage, nullptr); m_depthImage = VK_NULL_HANDLE; }
    if (m_depthMemory) { vkFreeMemory(m_device, m_depthMemory, nullptr); m_depthMemory = VK_NULL_HANDLE; }
}

void VulkanContext::createCommandBuffers() {
    VkCommandPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = m_graphicsFamily;
    if (vkCreateCommandPool(m_device, &pi, nullptr, &m_commandPool) != VK_SUCCESS) return;

    m_commandBuffers.resize(m_swapchainImageViews.size());
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = m_commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = static_cast<uint32_t>(m_commandBuffers.size());
    vkAllocateCommandBuffers(m_device, &ai, m_commandBuffers.data());
}

void VulkanContext::destroyCommandBuffers() {
    if (m_commandPool) { vkDestroyCommandPool(m_device, m_commandPool, nullptr); m_commandPool = VK_NULL_HANDLE; }
    m_commandBuffers.clear();
}

void VulkanContext::createSyncObjects() {
    uint32_t n = static_cast<uint32_t>(m_swapchainImages.size());
    if (n == 0) return;
    m_acquireFences.assign(n, VK_NULL_HANDLE);
    m_imageAvailable.assign(n, VK_NULL_HANDLE);
    m_renderFinished.assign(n, VK_NULL_HANDLE);

    VkFenceCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; // first acquire passes immediately
    VkSemaphoreCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32_t i = 0; i < n; ++i) {
        if (vkCreateFence(m_device, &fi, nullptr, &m_acquireFences[i]) != VK_SUCCESS) return;
        if (vkCreateSemaphore(m_device, &si, nullptr, &m_imageAvailable[i]) != VK_SUCCESS) return;
        if (vkCreateSemaphore(m_device, &si, nullptr, &m_renderFinished[i]) != VK_SUCCESS) return;
    }
}

void VulkanContext::destroySyncObjects() {
    for (auto f : m_acquireFences) if (f) vkDestroyFence(m_device, f, nullptr);
    for (auto s : m_imageAvailable) if (s) vkDestroySemaphore(m_device, s, nullptr);
    for (auto s : m_renderFinished) if (s) vkDestroySemaphore(m_device, s, nullptr);
    m_acquireFences.clear();
    m_imageAvailable.clear();
    m_renderFinished.clear();
}

bool VulkanContext::createDepthResources() {
    VkFormat depthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = depthFormat;
    ii.extent = { m_extent.width, m_extent.height, 1 };
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(m_device, &ii, nullptr, &m_depthImage) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(m_device, m_depthImage, &req);
    VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t typeIndex = UINT32_MAX;
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((req.memoryTypeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & wanted) == wanted) {
            typeIndex = i; break;
        }
    }
    if (typeIndex == UINT32_MAX) { GF_LOG_ERROR(kTag, "no suitable memory type for depth"); return false; }

    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = typeIndex;
    if (vkAllocateMemory(m_device, &ai, nullptr, &m_depthMemory) != VK_SUCCESS) {
        GF_LOG_ERROR(kTag, "depth memory allocation failed");
        return false;
    }
    vkBindImageMemory(m_device, m_depthImage, m_depthMemory, 0);

    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = m_depthImage;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = depthFormat;
    vi.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 };
    return vkCreateImageView(m_device, &vi, nullptr, &m_depthView) == VK_SUCCESS;
}

void VulkanContext::buildFramebuffers() {
    m_swapchainFramebuffers.resize(m_swapchainImageViews.size());
    for (size_t i = 0; i < m_swapchainImageViews.size(); ++i) {
        std::array<VkImageView, 2> attachments = { m_swapchainImageViews[i], m_depthView };
        VkFramebufferCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fi.renderPass = VK_NULL_HANDLE; // framebuffers are created per-render-pass by callers
        fi.attachmentCount = static_cast<uint32_t>(attachments.size());
        fi.pAttachments = attachments.data();
        fi.width = m_extent.width;
        fi.height = m_extent.height;
        fi.layers = 1;
        // NOTE: renderPass is left NULL here on purpose; ScenePass rebuilds
        // framebuffers with its own render pass. Kept for API compatibility.
        m_swapchainFramebuffers[i] = VK_NULL_HANDLE;
        (void)fi;
    }
}

void VulkanContext::resetAcquireFence(uint32_t imageIndex) const {
    if (imageIndex < m_acquireFences.size()) vkResetFences(m_device, 1, &m_acquireFences[imageIndex]);
}

bool VulkanContext::submitOneShot(VkCommandBuffer cb, VkPipelineStageFlags waitStage,
                                  VkSemaphore waitSem, uint32_t timeoutNs) {
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = waitSem ? 1 : 0;
    si.pWaitSemaphores = &waitSem;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 0;

    VkFenceCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    if (vkCreateFence(m_device, &fi, nullptr, &fence) != VK_SUCCESS) return false;

    VkQueue queue = m_graphicsQueue;
    if (vkQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) {
        vkDestroyFence(m_device, fence, nullptr);
        return false;
    }
    const VkResult waitR = vkWaitForFences(m_device, 1, &fence, VK_TRUE, timeoutNs);
    if (waitR != VK_SUCCESS)
        GF_LOG_ERROR("vulkan", "submitOneShot fence wait: %d", (int)waitR);
    vkDestroyFence(m_device, fence, nullptr);
    return true;
}

VkCommandBuffer VulkanContext::beginTransientCommandBuffer(VkCommandBufferUsageFlags usage) {
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = m_commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(m_device, &ai, &cb) != VK_SUCCESS) return VK_NULL_HANDLE;

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = usage;
    if (vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) {
        vkFreeCommandBuffers(m_device, m_commandPool, 1, &cb);
        return VK_NULL_HANDLE;
    }
    return cb;
}

void VulkanContext::endTransientCommandBuffer(VkCommandBuffer cb) {
    if (cb != VK_NULL_HANDLE) vkEndCommandBuffer(cb);
}

void VulkanContext::freeTransientCommandBuffer(VkCommandBuffer cb) {
    if (cb != VK_NULL_HANDLE && m_commandPool) vkFreeCommandBuffers(m_device, m_commandPool, 1, &cb);
}

const char* VulkanContext::formatName(VkFormat fmt) const {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_SRGB:      return "B8G8R8A8_SRGB";
        case VK_FORMAT_B8G8R8A8_UNORM:    return "B8G8R8A8_UNORM";
        case VK_FORMAT_R8G8B8A8_SRGB:     return "R8G8B8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_UNORM:    return "R8G8B8A8_UNORM";
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
        case VK_FORMAT_D32_SFLOAT_S8_UINT: return "D32_SFLOAT_S8_UINT";
        case VK_FORMAT_D24_UNORM_S8_UINT: return "D24_UNORM_S8_UINT";
        default:                          return "unknown";
    }
}

} // namespace glyphfall::render
