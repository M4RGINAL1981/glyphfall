// Window.cpp
#include "platform/Window.hpp"

#include "core/logging/Logger.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <vulkan/vulkan.h>

namespace glyphfall::platform {

Window::~Window() { destroy(); }

Window::Window(Window&& other) noexcept
    : m_window(other.m_window), m_surface(other.m_surface),
      m_focused(other.m_focused), m_minimized(other.m_minimized) {
    other.m_window = nullptr;
    other.m_surface = VK_NULL_HANDLE;
}

Window& Window::operator=(Window&& other) noexcept {
    if (this != &other) {
        destroy();
        m_window = other.m_window;
        m_surface = other.m_surface;
        m_focused = other.m_focused;
        m_minimized = other.m_minimized;
        other.m_window = nullptr;
        other.m_surface = VK_NULL_HANDLE;
    }
    return *this;
}

bool Window::create(const WindowConfig& cfg) {
    if (m_window) {
        GF_LOG_WARN("Window", "create called on an existing window");
        return true;
    }
    Uint32 flags = 0;
    if (cfg.resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (cfg.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    // SDL_WINDOW_VULKAN lets SDL3 provide vkGetPhysicalDeviceSurfacePresentModesKHR etc.
    flags |= SDL_WINDOW_VULKAN;

    m_window = SDL_CreateWindow(cfg.title.c_str(), cfg.width, cfg.height, flags);
    if (!m_window) {
        GF_LOG_ERROR("Window", "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    // SDL3 убрали per-window FPS-лимит и aspect-ratio с nullptr-аргументами;
    // ограничение кадров выполняет fixed-timestep цикл (TimeStep).
    GF_LOG_INFO("Window", "Window '%s' created (%dx%d logical)", cfg.title.c_str(), cfg.width, cfg.height);
    return true;
}

void Window::destroy() {
    destroyVulkanSurface();
    if (m_window) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
        GF_LOG_INFO("Window", "Window destroyed");

    }
}

bool Window::createVulkanSurface(VkInstance instance) {
    if (!m_window || !instance) {
        GF_LOG_ERROR("Window", "createVulkanSurface: bad args");
        return false;
    }
    // SDL3 owns platform surface creation (SDL_vulkan.h).
    if (!SDL_Vulkan_CreateSurface(m_window, instance, nullptr, &m_surface)) {
        GF_LOG_ERROR("Window", "SDL_Vulkan_CreateSurface failed: %s", SDL_GetError());
        return false;
    }
    GF_LOG_INFO("Window", "Vulkan surface created");
    return true;
}

void Window::destroyVulkanSurface() {
    // Surface destruction needs a device; stored on the renderer, not here.
    // Kept as a no-op guard so callers may still invoke it safely.
    m_surface = VK_NULL_HANDLE;
}

uint32_t Window::width() const noexcept {
    int w = 0, h = 0;
    SDL_GetWindowSize(m_window, &w, &h);
    return static_cast<uint32_t>(w);
}

uint32_t Window::height() const noexcept {
    int w = 0, h = 0;
    SDL_GetWindowSize(m_window, &w, &h);
    return static_cast<uint32_t>(h);
}

float Window::contentScale() const noexcept {
    // SDL3: возвращает float напрямую.
    const float scale = SDL_GetWindowDisplayScale(m_window);
    return scale > 0.f ? scale : 1.f;
}

VkExtent2D Window::framebufferExtent() const {
    int fw = 0, fh = 0;
    SDL_GetWindowSizeInPixels(m_window, &fw, &fh);
    VkExtent2D e{static_cast<uint32_t>(std::max(fw, 1)),
                 static_cast<uint32_t>(std::max(fh, 1))};
    return e;
}

void Window::pollEvents() { SDL_PollEvent(nullptr); }

void Window::setVSync(int syncInterval) {
    // SDL3: SDL_SetWindowSurfaceVSync(window, vsync) — 0 выкл, 1 = presentation interval.
    if (m_window && !SDL_SetWindowSurfaceVSync(m_window, syncInterval)) {
        GF_LOG_WARN("Window", "SDL_SetWindowSurfaceVSync failed: %s", SDL_GetError());
    }
}

} // namespace glyphfall::platform
