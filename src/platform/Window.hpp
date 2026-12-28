// Window.hpp — SDL3 window wrapper: Vulkan surface, resize/focus, DPI.
#pragma once
#include <SDL3/SDL.h>
#include <vulkan/vulkan.h>
#include <string>

namespace glyphfall::platform {

struct WindowConfig {
    std::string title = "Glyphfall";
    int width = 1280;
    int height = 720;
    bool resizable = true;
    bool fullscreen = false;
    uint32_t targetFps = 0; // 0 = unlimited
};

class Window {
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&& other) noexcept;
    Window& operator=(Window&& other) noexcept;

    bool create(const WindowConfig& cfg);
    void destroy();

    [[nodiscard]] bool valid() const noexcept { return m_window != nullptr; }
    [[nodiscard]] SDL_Window* handle() const noexcept { return m_window; }

    // Creates a VkSurfaceKHR for this window. Instance must outlive the surface.
    bool createVulkanSurface(VkInstance instance);
    void destroyVulkanSurface();
    [[nodiscard]] VkSurfaceKHR vulkanSurface() const noexcept { return m_surface; }

    [[nodiscard]] uint32_t width() const noexcept;
    [[nodiscard]] uint32_t height() const noexcept;
    [[nodiscard]] float contentScale() const noexcept; // DPI factor
    [[nodiscard]] bool focused() const noexcept { return m_focused; }
    [[nodiscard]] bool minimized() const noexcept { return m_minimized; }
    void setFocused(bool f) noexcept { m_focused = f; }
    void setMinimized(bool m) noexcept { m_minimized = m; }
    [[nodiscard]] VkExtent2D framebufferExtent() const;

    void pollEvents();
    void setVSync(int syncInterval);

private:
    SDL_Window* m_window = nullptr;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    bool m_focused = true;
    bool m_minimized = false;
};

} // namespace glyphfall::platform
