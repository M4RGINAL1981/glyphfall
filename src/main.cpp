// main.cpp — Glyphfall entry point: window, config, fixed-timestep loop,
// Vulkan context + ScenePass (HDR offscreen -> presentation blit).
#include <cstdlib>
#include "core/config/Config.hpp"
#include "core/logging/Logger.hpp"
#include "core/time/TimeStep.hpp"

#include "platform/Input.hpp"
#include "platform/Window.hpp"

#include "render/AsciiPass.hpp"
#include "render/ScenePass.hpp"
#include "render/VulkanContext.hpp"
#include "assets/MeshLoader.hpp"
#include "assets/meshes/ProceduralMesh.hpp"
#include "game/PlayerController.hpp"
#include "combat/DummyCombatant.hpp"
#include "combat/Raider.hpp"
#include "audio/AudioBus.hpp"
#include "game/Particles.hpp"
#include "game/ArcaneBolt.hpp"
#include "ui/HudOverlay.hpp"

#include <SDL3/SDL.h>
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace gf = glyphfall;

bool g_showScene = false; // TEMP DEBUG: raw scene without ASCII (toggle F3)
// initialized from GF_SHOW_F3 below (main.cpp statics live in same TU)
gf::ui::HudOverlay g_hud;  // HUD overlay (defined here, used by PumpEvents)
gf::audio::AudioBus g_audio; // procedural SFX bus (miniaudio)
gf::game::ParticleSystem g_particles; // CPU-simmed billboard cinders/motes
float     g_emberAccum = 0.0f;
float     g_moteAccum  = 0.0f;

// Audio trigger state (fixed-step edge detection).
gf::game::PlayerState g_prevPlayerState = gf::game::PlayerState::Idle;
glm::vec3 g_prevPlayerPos{0.0f, 0.0f, 0.0f};
float     g_stepAccum      = 0.0f;
bool      g_prevDummyAlive = true;

namespace {

// Pumps SDL events into a small ring and feeds Input. Sets `running=false` on quit.
void PumpEvents(gf::platform::Input& input, bool& running) {
    SDL_Event e;
    SDL_Event events[32];
    std::size_t count = 0;
    while (count < 32 && SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) {
            running = false;
        } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F3) {
            g_showScene = !g_showScene; // TEMP DEBUG toggle
        }
        g_hud.processEvent(e);
        events[count++] = e;
    }
    input.beginFrame(events, count);
}

} // namespace

// Factorio-style top-down camera: looks at a ground target from a steep
// angle; WASD pans the target, wheel zooms, Q/E rotates yaw. ASCII cell size
// follows the zoom distance -> glyph LOD when zooming out/in.
glm::vec3 g_camTarget{0.f, 0.f, 6.f};
float     g_camYaw     = 0.f;
gf::game::PlayerController   g_player;
gf::combat::DummyCombatant   g_dummy;
std::array<gf::combat::Raider, 3> g_raid;      // pillar-ring raiders
std::array<bool, 3> g_prevRaidAlive{true, true, true};
gf::game::ArcaneBoltSystem   g_bolts;
float    g_castCooldown = 0.f;  // seconds until the next bolt cast
bool     g_lockOn      = false; // lock-on to the dummy (Q toggles)
float    g_fps         = 0.f;   // smoothed FPS for the HUD
float     g_camDist    = 26.f;   // current (smoothed)
float     g_camDistGoal = 26.f;  // wheel target

// Debug hooks (headless HDR dumps): GF_CAM_FREE=1 disables the player spring,
// GF_CAM_TARGET="x y z" and GF_CAM_DIST set the starting framing.
bool      g_camFree   = std::getenv("GF_CAM_FREE") != nullptr;
static void applyCameraDebugOverrides() {
  if (std::getenv("GF_SHOW_F3")) g_showScene = true; // headless F3 equivalent
  if (const char* cd = std::getenv("GF_CAM_DIST")) {
    g_camDist = g_camDistGoal = static_cast<float>(std::atof(cd));
  }
  if (const char* ct = std::getenv("GF_CAM_TARGET")) {
    std::sscanf(ct, "%f %f %f", &g_camTarget.x, &g_camTarget.y, &g_camTarget.z);
  }
}
constexpr float kCamPitch = -1.02f;  // ~58 deg down: readable top-down
constexpr float kCamSens  = 0.0035f; // rad per pixel (right-drag yaw)
constexpr float kCamSpeed = 14.f;    // m/s pan
constexpr float kDistMin  = 9.f;
constexpr float kDistMax  = 70.f;
constexpr float kFovDeg   = 55.f;
constexpr float kNearZ    = 0.1f;
constexpr float kFarZ     = 250.f;

int main(int argc, char** argv) {
    applyCameraDebugOverrides();
    using namespace gf::core;
    using namespace gf::platform;
    using namespace gf::render;
    using namespace gf::assets;

    GF_LOG_INFO("boot", "Glyphfall starting");

    // ---- Config ----------------------------------------------------------
    std::filesystem::path configPath = "assets/config/game.cfg";
    if (argc > 1) configPath = argv[1];
    if (!std::filesystem::exists(configPath)) {
        Config def;
        if (def.Save(configPath)) {
            GF_LOG_INFO("config", "Wrote default config to %s", configPath.string().c_str());
        } else {
            GF_LOG_WARN("config", "Could not save default config, using defaults in memory");
        }
    }
    Config cfg = Config::Load(configPath);

    // ---- Window ----------------------------------------------------------
    Window window;
    // Fully qualified: `WindowConfig` exists in both core::config and platform.
    gf::platform::WindowConfig wcfg;
    wcfg.title      = cfg.window.title;
    wcfg.width      = cfg.window.width;
    wcfg.height     = cfg.window.height;
    wcfg.fullscreen = cfg.window.fullscreen;
    if (!window.create(wcfg)) {
        GF_LOG_ERROR("window", "Failed to create window");
        return 1;
    }
    window.setVSync(cfg.window.vsync ? 1 : 0);

    // ---- Input -----------------------------------------------------------
    Input input;
    input.rebuildDefaults();

    // ---- Vulkan (two-phase: instance first, surface from the window) ------
    gf::render::VulkanContext ctx;
    gf::render::VulkanContextConfig vcfg;
    vcfg.appName = cfg.window.title.c_str();
    vcfg.enableValidation = true; // layers may be absent on release machines
    if (!ctx.initializeInstance(vcfg)) {
        GF_LOG_ERROR("vulkan", "Failed to create Vulkan instance");
        window.destroy();
        return 1;
    }
    if (!window.createVulkanSurface(ctx.instance())) {
        GF_LOG_ERROR("vulkan", "Failed to create window surface");
        ctx.shutdown();
        window.destroy();
        return 1;
    }
    VkExtent2D extent = window.framebufferExtent();
    if (extent.width == 0 || extent.height == 0) {
        extent = {static_cast<uint32_t>(window.width()),
                  static_cast<uint32_t>(window.height())};
    }
    if (!ctx.initialize(vcfg, window.vulkanSurface(), extent.width, extent.height)) {
        GF_LOG_ERROR("vulkan", "Failed to initialize Vulkan device/swapchain");
        window.destroyVulkanSurface();
        ctx.shutdown();
        window.destroy();
        return 1;
    }
    GF_LOG_INFO("vulkan", "Swapchain %ux%u format=%s present=%d frames=%u",
                extent.width, extent.height, ctx.formatName(ctx.surfaceFormat().format),
                static_cast<int>(ctx.presentMode()), ctx.frameCount());

    // ---- Scene ------------------------------------------------------------
    gf::render::ScenePass scene;
    if (!scene.initialize(ctx, extent.width, extent.height)) {
        GF_LOG_ERROR("scene", "Failed to initialize ScenePass");
        ctx.shutdown();
        window.destroyVulkanSurface();
        window.destroy();
        return 1;
    }

    // Static world: arena floor, tower, ruined pillars ring, water, bonfire, moss.
    std::vector<Mesh> statics;
    statics.push_back(MakeArenaFloor(24.0f, 32));
    statics.push_back(MakeTower(3.0f, 12.0f));
    for (int i = 0; i < 8; ++i) {
        const float a = (static_cast<float>(i) / 8.0f) * 6.2831853f;
        Mesh pillar = MakeRuinPillar(0.6f, 2.2f + (i % 3) * 0.7f);
        // Translate into a ring around the tower (world-space bake).
        for (auto& v : pillar.Vertices) {
            v.Position.x += std::cos(a) * 10.0f;
            v.Position.z += std::sin(a) * 10.0f;
        }
        statics.push_back(std::move(pillar));
    }
    Mesh water = MakeWaterPlane(70.0f, 8);
    // Sink water below the arena floor (y=0) so it reads as a moat, not a lid.
    for (auto& v : water.Vertices) v.Position.y -= 0.55f;
    statics.push_back(std::move(water));
    statics.push_back(MakeBonfire());
    statics.push_back(MakeMossPatch(3.0f, 14));
    // Arcane rune rings: one close around the tower base, one wider outside
    // the pillar ring. Both are flat Magic-material bands animated in
    // scene.frag (rotating sweep), so they read as rotating magic circles.
    statics.push_back(MakeRuneRing(6.0f, 28, 0.06f, 0.55f));
    statics.push_back(MakeRuneRing(11.5f, 44, 0.06f, 0.35f));
    // Debug: per-mesh bounds so a runaway generator is obvious in the log.
    for (size_t i = 0; i < statics.size(); ++i) {
        glm::vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        for (const auto& v : statics[i].Vertices) {
            lo = glm::min(lo, v.Position);
            hi = glm::max(hi, v.Position);
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "static[%zu] verts=%zu tris=%zu bounds=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)",
                      i, statics[i].Vertices.size(), statics[i].Indices.size() / 3,
                      lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        GF_LOG_INFO("scene", buf);
    }
    // Imported low-poly props: crate.glb / rock.glb scattered on the ring
    // between the tower and the pillar ring. Each file is parsed once, then
    // cloned per instance with a deterministic transform (uniform scale to a
    // target size, yaw, ground-snapped placement).
    {
        auto loadProp = [](const char* file) -> Mesh {
            MeshLoadResult r = MeshLoader::Load(std::string("assets/models/") + file);
            if (!r.ok) {
                GF_LOG_WARN("scene", "prop load failed: %s (%s)", file, r.error.c_str());
                return {};
            }
            GF_LOG_INFO("scene", "prop loaded: %s verts=%zu tris=%zu",
                        file, r.mesh.Vertices.size(), r.mesh.Indices.size() / 3);
            return std::move(r.mesh);
        };

        auto boundsOf = [](const Mesh& m, glm::vec3& lo, glm::vec3& hi) {
            lo = {1e30f, 1e30f, 1e30f};
            hi = {-1e30f, -1e30f, -1e30f};
            for (const auto& v : m.Vertices) {
                lo = glm::min(lo, v.Position);
                hi = glm::max(hi, v.Position);
            }
        };

        // Uniform-scale to targetSize, yaw-rotate, snap the bottom to y=0,
        // then translate to `pos`.
        auto placeProp = [&boundsOf](const Mesh& src, float targetSize, float yaw, glm::vec3 pos) -> Mesh {
            Mesh out = src;
            glm::vec3 lo, hi;
            boundsOf(src, lo, hi);
            const float extent = glm::max(glm::max(hi.x - lo.x, hi.y - lo.y), hi.z - lo.z);
            const float s = (extent > 1e-5f) ? (targetSize / extent) : 1.0f;
            const float c = std::cos(yaw), sn = std::sin(yaw);
            for (auto& v : out.Vertices) {
                glm::vec3 p = v.Position * s;
                v.Position = glm::vec3(c * p.x + sn * p.z, p.y, -sn * p.x + c * p.z) + pos;
                v.Position.y -= lo.y * s; // bottom sits on the floor plane
                glm::vec3 n = v.Normal;
                v.Normal = glm::vec3(c * n.x + sn * n.z, n.y, -sn * n.x + c * n.z);
            }
            return out;
        };

        Mesh crate = loadProp("crate.glb");
        Mesh rock = loadProp("rock.glb");

        uint32_t seed = 0x9e3779b9u;
        auto rnd = [&]() {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>(seed >> 8) / 16777216.0f;
        };

        for (int i = 0; i < 6 && !crate.Vertices.empty(); ++i) {
            const float a = rnd() * 6.2831853f;
            const float r = 6.5f + rnd() * 3.0f;
            statics.push_back(placeProp(crate, 0.9f + rnd() * 0.4f, rnd() * 6.2831853f,
                                        {std::cos(a) * r, 0.0f, std::sin(a) * r}));
        }
        for (int i = 0; i < 8 && !rock.Vertices.empty(); ++i) {
            const float a = rnd() * 6.2831853f;
            const float r = 12.5f + rnd() * 6.0f;
            statics.push_back(placeProp(rock, 0.5f + rnd() * 0.6f, rnd() * 6.2831853f,
                                        {std::cos(a) * r, 0.0f, std::sin(a) * r}));
        }
    }

    // Planar reflection set: everything except the water plane and the arena
    // floor (mirroring those would just put backfaces under the surface).
    // Mirrored across the water plane y=-0.55, normals flipped; winding stays
    // because the scene pipeline disables backface culling.
    {
        constexpr float kWaterY = -0.55f;
        std::vector<Mesh> reflStatics;
        for (const Mesh& src : statics) {
            if (src.Vertices.empty()) continue;
            const auto mat = src.Vertices[0].Material;
            if (mat == MaterialId::Water || mat == MaterialId::Ground) continue;
            Mesh m = src;
            for (auto& v : m.Vertices) {
                v.Position.y = 2.0f * kWaterY - v.Position.y;
                v.Normal.y = -v.Normal.y;
            }
            reflStatics.push_back(std::move(m));
        }
        scene.setReflectionMeshes(std::move(reflStatics));
    }

    scene.setStaticMeshes(std::move(statics));

    // Dynamic: training dummy near the tower + the player avatar. The avatar
    // mesh is re-positioned every frame — the game is third-person: a visible
    // low-poly character stands on the ground and the camera follows it.
    // Clean origin-centred templates; world placement happens per frame.
    Mesh dummyTemplate = MakeMannequin(1.8f);
    Mesh playerTemplate = MakeMannequin(1.8f);
    g_player.reset(glm::vec3{0.f, 0.f, 6.f});
    g_dummy.reset(glm::vec3{4.f, 0.f, -2.f});
    // Raiders spawn on the pillar ring (radius 10), facing the tower.
    for (int i = 0; i < 3; ++i) {
        const float a = 0.7f + static_cast<float>(i) * 2.1f;
        const glm::vec3 spawn{std::cos(a) * 10.0f, 0.f, std::sin(a) * 10.0f};
        g_raid[i].reset(spawn, std::atan2(-spawn.x, -spawn.z));
    }

    // ---- ASCII presentation pass (replaces the provisional HDR blit) ------
    gf::render::AsciiPass ascii;
    if (!ascii.initialize(ctx, extent.width, extent.height)) {
        GF_LOG_ERROR("ascii", "Failed to initialize AsciiPass");
        scene.shutdown();
        ctx.shutdown();
        window.destroyVulkanSurface();
        window.destroy();
        return 1;
    }
    ascii.setTargets(scene.hdrColorView(), scene.matInfoView());
    ascii.setCellSize(6.5f, 13.0f);
    if (!g_audio.initialize()) {
        GF_LOG_WARN("audio", "no audio device — running silent");
    } else {
        g_audio.setAmbientOn(true);
    }

    if (!g_hud.init(ctx, window.handle())) {
        GF_LOG_WARN("ui", "HUD disabled (init failed)");
    }

    // ---- Game loop (fixed 60 Hz simulation, variable render) ------------
    TimeStep step(60, 5);
    using clock = std::chrono::steady_clock;
    auto prev = clock::now();
    bool running = true;
    int frames = 0;
    // TEMP DEBUG: GF_FRAMES=N exits the loop after N iterations (headless smoke).
    const int g_frameLimit = []() {
        if (const char* v = std::getenv("GF_FRAMES")) {
            const int n = std::atoi(v);
            if (n > 0) return n;
        }
        return 0;
    }();
    double fpsAccum = 0.0;
    float elapsed = 0.0f;
    uint32_t currentImage = 0;
    bool imageAcquired = false;
    int loopIter = 0;
    int acquireOutdated = 0;

    // TEMP DEBUG: copy the final swapchain image to the host and write a P6 PPM,
    // so the ASCII output (and HUD) can be inspected without a screen grab.
    auto dumpSwapchainFrame = [&ctx](uint32_t image, VkExtent2D ext,
                                     VkFormat fmt, const char* path) {
        if (fmt != VK_FORMAT_B8G8R8A8_UNORM && fmt != VK_FORMAT_B8G8R8A8_SRGB) {
            GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: unsupported fmt %s",
                         ctx.formatName(fmt));
            return;
        }
        const VkDeviceSize size = static_cast<VkDeviceSize>(ext.width) * ext.height * 4;
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        auto cleanup = [&]() {
            if (cb != VK_NULL_HANDLE) vkFreeCommandBuffers(ctx.device(), pool, 1, &cb);
            if (pool != VK_NULL_HANDLE) vkDestroyCommandPool(ctx.device(), pool, nullptr);
            if (buf != VK_NULL_HANDLE) vkDestroyBuffer(ctx.device(), buf, nullptr);
            if (mem != VK_NULL_HANDLE) vkFreeMemory(ctx.device(), mem, nullptr);
        };
        {
            VkBufferCreateInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bi.size = size;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkMemoryRequirements mr{};
            const VkResult br = vkCreateBuffer(ctx.device(), &bi, nullptr, &buf);
            if (br != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: buffer create failed");
                cleanup();
                return;
            }
            vkGetBufferMemoryRequirements(ctx.device(), buf, &mr);
            const uint32_t mt = ctx.findMemoryType(mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            VkMemoryAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ai.allocationSize = mr.size;
            ai.memoryTypeIndex = mt;
            if (vkAllocateMemory(ctx.device(), &ai, nullptr, &mem) != VK_SUCCESS ||
                vkBindBufferMemory(ctx.device(), buf, mem, 0) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: memory alloc failed");
                cleanup();
                return;
            }
            VkCommandPoolCreateInfo pi{};
            pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pi.queueFamilyIndex = ctx.graphicsQueueFamily();
            pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            VkCommandBufferAllocateInfo cai{};
            cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            cai.commandPool = VK_NULL_HANDLE;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            if (vkCreateCommandPool(ctx.device(), &pi, nullptr, &pool) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: pool create failed");
                cleanup();
                return;
            }
            cai.commandPool = pool;
            if (vkAllocateCommandBuffers(ctx.device(), &cai, &cb) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: cb alloc failed");
                cleanup();
                return;
            }
            VkCommandBufferBeginInfo bi2{};
            bi2.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi2.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cb, &bi2);
            // swapchain image is in PRESENT_SRC layout after the render pass.
            VkImageMemoryBarrier bar{};
            bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            bar.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            bar.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; // render pass writes
            bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            bar.image = ctx.swapchainImages()[image];
            bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cb,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &bar);
            VkBufferImageCopy copy{};
            copy.bufferRowLength = ext.width;
            copy.bufferImageHeight = ext.height;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageOffset = {0, 0, 0};
            copy.imageExtent = {ext.width, ext.height, 1};
            vkCmdCopyImageToBuffer(cb, ctx.swapchainImages()[image],
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &copy);
            VkImageMemoryBarrier back{};
            back = bar;
            back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
            vkCmdPipelineBarrier(cb,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
            vkEndCommandBuffer(cb);
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cb;
            if (vkQueueSubmit(ctx.graphicsQueue(), 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: submit failed");
                cleanup();
                return;
            }
            vkQueueWaitIdle(ctx.graphicsQueue());
            void* mapped = nullptr;
            if (vkMapMemory(ctx.device(), mem, 0, size, 0, &mapped) == VK_SUCCESS) {
                FILE* f = nullptr;
                if (fopen_s(&f, path, "wb") == 0 && f) {
                    fprintf(f, "P6\n%d %d\n255\n", ext.width, ext.height);
                    // BGRA -> RGB
                    const uint8_t* px = static_cast<const uint8_t*>(mapped);
                    for (VkDeviceSize i = 0; i < ext.width * ext.height; ++i) {
                        fputc(px[i * 4 + 2], f);
                        fputc(px[i * 4 + 1], f);
                        fputc(px[i * 4 + 0], f);
                    }
                    fclose(f);
                    GF_LOG_INFO("boot", "swapchain dumped to %s (%ux%u)", path, ext.width, ext.height);
                } else {
                    GF_LOG_ERROR("vulkan", "dumpSwapchainFrame: cannot open %s", path);
                }
                vkUnmapMemory(ctx.device(), mem);
            }
        }
        cleanup();
    };

    GF_LOG_INFO("boot", "Entering main loop");
    while (running) {
        if (loopIter < 5)
            GF_LOG_INFO("trace", "iter %d start", loopIter);
        const auto now = clock::now();
        const double dt = std::chrono::duration<double>(now - prev).count();
        prev = now;
        elapsed += static_cast<float>(dt);

        PumpEvents(input, running);
        if (!running) break;

        // --- Resize handling ----------------------------------------------
        const VkExtent2D newExtent = window.framebufferExtent();
        if (newExtent.width > 0 && newExtent.height > 0 &&
            (newExtent.width != ctx.swapchainExtent().width ||
             newExtent.height != ctx.swapchainExtent().height)) {
            if (ctx.recreateSwapchain(newExtent.width, newExtent.height) &&
                scene.resize(ctx, newExtent.width, newExtent.height) &&
                ascii.resize(ctx, newExtent.width, newExtent.height)) {
                ascii.setTargets(scene.hdrColorView(), scene.matInfoView());
                g_hud.rebuild(ctx);
                imageAcquired = false; // old image index is invalid
            } else {
                GF_LOG_ERROR("vulkan", "Swapchain recreate failed");
                running = false;
                break;
            }
        }

        // --- Factorio-style camera ---------------------------------------
        // Right-mouse drag rotates the yaw.
        if (input.sample().mouseLatched) {
            g_camYaw += input.sample().mouseDX * kCamSens;
        }
        // Smooth zoom toward the wheel goal (exponential ease).
        g_camDistGoal = std::clamp(g_camDistGoal * std::exp(-input.sample().wheel * 0.12f),
                                   kDistMin, kDistMax);
        g_camDist += (g_camDistGoal - g_camDist) * std::min(1.0f, 8.0f * static_cast<float>(dt));

        // Lock-on toggle (Q only — RMB stays reserved for camera drag).
        if (input.pressed(Action::LockOn)) {
            g_lockOn = !g_lockOn;
            GF_LOG_INFO("combat", g_lockOn ? "lock-on: ON" : "lock-on: OFF");
        }

        // Camera-relative world movement direction for the player FSM.
        const glm::vec3 flatFwd{std::sin(g_camYaw), 0.f, -std::cos(g_camYaw)};
        const glm::vec3 flatRight{std::cos(g_camYaw), 0.f, std::sin(g_camYaw)};
        const glm::vec2 mv = input.movement();
        glm::vec3 moveDir = flatRight * mv.x + flatFwd * mv.y;
        if (glm::length(moveDir) > 1.0f) moveDir = glm::normalize(moveDir);

        // While locked on, the camera yaw eases toward the dummy so the
        // player always faces the fight (DS3 lock-on feel).
        if (g_lockOn && g_dummy.alive()) {
            glm::vec3 toDummy = g_dummy.position() - g_player.position();
            toDummy.y = 0.f;
            if (glm::length(toDummy) > 0.5f) {
                const float want = std::atan2(toDummy.x, -toDummy.z);
                g_camYaw += std::remainder(want - g_camYaw, 6.2831853f)
                          * std::min(1.0f, 6.0f * static_cast<float>(dt));
            }
        }

        // Camera target springs after the avatar (skipped in debug free-cam).
        if (!g_camFree) {
          const glm::vec3 springGoal{g_player.position().x, 0.f, g_player.position().z};
          g_camTarget += (springGoal - g_camTarget) * std::min(1.0f, 6.0f * static_cast<float>(dt));
        }

        const glm::vec3 front{
            std::sin(g_camYaw) * std::cos(kCamPitch),
            std::sin(kCamPitch),
            -std::cos(g_camYaw) * std::cos(kCamPitch)};
        const glm::vec3 g_camPos = g_camTarget - front * g_camDist;

        // --- Fixed simulation: player FSM + dummy combat -------------------
        const int steps = step.Update(dt);
        for (int i = 0; i < steps; ++i) {
            gf::game::InputFrame inf;
            inf.moveDir = moveDir;
            inf.sprint = input.held(Action::Sprint);
            inf.dodgePressed = input.consumeBufferedPress(Action::Dodge, 6, input.frame());
            inf.attackPressed = input.consumeBufferedPress(Action::Attack, 6, input.frame());
            inf.parryPressed = input.consumeBufferedPress(Action::Parry, 6, input.frame());
            const gf::game::HitEvent hit = g_player.step(inf);
            if (hit.valid && g_dummy.takeHit(hit)) {
                g_audio.play(gf::audio::SoundId::HitFlesh, 0.8f);
                // Sparks fly off the impact point on the dummy's chest.
                const glm::vec3 chest = g_dummy.position() + glm::vec3{0.f, 1.0f, 0.f};
                g_particles.burst(chest, 10, 6.0f, 1.0f, 0.45f, 0.07f,
                                  MaterialId::Ember, gf::game::ParticleKind::Spark);
            }
            g_dummy.update(gf::game::PlayerController::kFixedDt,
                           g_player.position(), g_player.iFramesActive());
            if (g_dummy.consumeCounterHit()) {
                if (g_player.parryActive()) {
                    g_player.onParrySuccess();
                    g_dummy.parried();
                    g_audio.play(gf::audio::SoundId::HitParry, 0.9f);
                    // Arcane flash at the clash point between the two.
                    const glm::vec3 mid = (g_player.position() + g_dummy.position()) * 0.5f
                                        + glm::vec3{0.f, 1.0f, 0.f};
                    g_particles.burst(mid, 8, 3.0f, 0.7f, 0.8f, 0.09f,
                                      MaterialId::Magic, gf::game::ParticleKind::Mote);
                    // (parry clash stays arcane-blue: Magic ramp)
                } else {
                    g_player.takeDamage(12.0f);
                    g_audio.play(gf::audio::SoundId::PlayerHurt, 0.85f);
                    g_particles.burst(g_player.position() + glm::vec3{0.f, 1.0f, 0.f},
                                      6, 5.0f, 0.9f, 0.45f, 0.06f,
                                      MaterialId::Ember, gf::game::ParticleKind::Spark);
                }
            }
            // Dummy death / respawn edge.
            if (!g_dummy.alive() && g_prevDummyAlive) {
                g_audio.play(gf::audio::SoundId::DummyDeath, 0.9f);
                // Death burst: a fat shower of cinders.
                const glm::vec3 pos = g_dummy.position() + glm::vec3{0.f, 0.8f, 0.f};
                g_particles.burst(pos, 24, 7.0f, 1.2f, 0.9f, 0.10f,
                                  MaterialId::Ember, gf::game::ParticleKind::Ember);
            }
            g_prevDummyAlive = g_dummy.alive();

            // --- Raiders: chase, swing, take the same HitEvents ------------
            for (size_t ri = 0; ri < g_raid.size(); ++ri) {
                gf::combat::Raider& r = g_raid[ri];
                if (hit.valid && r.takeHit(hit)) {
                    g_audio.play(gf::audio::SoundId::HitFlesh, 0.8f);
                    const glm::vec3 chest = r.position() + glm::vec3{0.f, 1.0f, 0.f};
                    g_particles.burst(chest, 10, 6.0f, 1.0f, 0.45f, 0.07f,
                                      MaterialId::Ember, gf::game::ParticleKind::Spark);
                }
                r.update(gf::game::PlayerController::kFixedDt,
                         g_player.position(), g_player.iFramesActive());
                if (r.consumeAttackHit()) {
                    if (g_player.parryActive()) {
                        g_player.onParrySuccess();
                        r.staggered();
                        g_audio.play(gf::audio::SoundId::HitParry, 0.9f);
                        const glm::vec3 mid = (g_player.position() + r.position()) * 0.5f
                                            + glm::vec3{0.f, 1.0f, 0.f};
                        g_particles.burst(mid, 8, 3.0f, 0.7f, 0.8f, 0.09f,
                                          MaterialId::Magic, gf::game::ParticleKind::Mote);
                    } else {
                        g_player.takeDamage(10.0f);
                        g_audio.play(gf::audio::SoundId::PlayerHurt, 0.85f);
                        g_particles.burst(g_player.position() + glm::vec3{0.f, 1.0f, 0.f},
                                          6, 5.0f, 0.9f, 0.45f, 0.06f,
                                          MaterialId::Ember, gf::game::ParticleKind::Spark);
                    }
                }
                if (!r.alive() && g_prevRaidAlive[i]) {
                    g_audio.play(gf::audio::SoundId::DummyDeath, 0.9f);
                    const glm::vec3 pos = r.position() + glm::vec3{0.f, 0.8f, 0.f};
                    g_particles.burst(pos, 24, 7.0f, 1.2f, 0.9f, 0.10f,
                                      MaterialId::Ember, gf::game::ParticleKind::Ember);
                }
                g_prevRaidAlive[i] = r.alive();
            }

            // --- Arcane bolt (G): cast, flight, dummy hit, mote trail ------
            {
                constexpr float kDt = gf::game::PlayerController::kFixedDt;
                g_castCooldown = std::max(0.f, g_castCooldown - kDt);
                if (input.consumeBufferedPress(Action::Cast, 6, input.frame()) &&
                    g_castCooldown <= 0.f) {
                    g_castCooldown = 0.35f;
                    const glm::vec3 origin = g_player.position() + glm::vec3{0.f, 1.1f, 0.f};
                    glm::vec3 dir;
                    if (g_lockOn) {
                        dir = g_dummy.position() + glm::vec3{0.f, 1.0f, 0.f} - origin;
                    } else {
                        // Fly where the top-down camera looks (horizontal part).
                        dir = glm::vec3(front.x, 0.f, front.z);
                    }
                    if (glm::length(dir) < 1e-4f) dir = glm::vec3{0.f, 0.f, 1.f};
                    g_bolts.spawn(origin, dir);
                    g_audio.play(gf::audio::SoundId::AttackSwing, 0.8f);
                    g_particles.burst(origin, 6, 2.0f, 0.6f, 0.5f, 0.06f,
                                      MaterialId::Magic, gf::game::ParticleKind::Mote);
                }
                glm::vec3 boltHitPos{};
                bool boltHit = false;
                g_bolts.update(kDt, g_dummy.position() + glm::vec3{0.f, 1.0f, 0.f},
                               0.6f, boltHitPos, boltHit);
                if (boltHit) {
                    const gf::game::HitEvent bh{boltHitPos, 1.0f, 16.0f, 2.5f, true};
                    if (g_dummy.takeHit(bh)) {
                        g_audio.play(gf::audio::SoundId::HitParry, 0.7f);
                        g_particles.burst(boltHitPos, 14, 5.0f, 0.8f, 0.6f, 0.08f,
                                          MaterialId::Magic, gf::game::ParticleKind::Mote);
                    }
                }
                // Trail: one drifting mote per alive bolt per fixed step.
                for (const auto& b : g_bolts.bolts()) {
                    if (b.alive) {
                        g_particles.burst(b.pos, 1, 0.3f, 0.5f, 0.35f, 0.05f,
                                          MaterialId::Magic, gf::game::ParticleKind::Mote);
                    }
                }
            }

            // --- Audio: state edges + distance-driven footsteps ------------
            {
                const auto st = g_player.state();
                if (st != g_prevPlayerState) {
                    using PS = gf::game::PlayerState;
                    using ASID = gf::audio::SoundId;
                    if (st == PS::Roll) g_audio.play(ASID::Roll, 0.8f);
                    else if (st == PS::Attack) g_audio.play(ASID::AttackSwing, 0.7f);
                    else if (st == PS::Dead) g_audio.play(ASID::PlayerDeath, 0.9f);
                    g_prevPlayerState = st;
                }
                const glm::vec3 pp = g_player.position();
                g_stepAccum += glm::distance(pp, g_prevPlayerPos);
                g_prevPlayerPos = pp;
                if (st == gf::game::PlayerState::Run) {
                    const float stride = inf.sprint ? 2.2f : 3.0f;
                    if (g_stepAccum >= stride) {
                        g_stepAccum = 0.0f;
                        g_audio.play(gf::audio::SoundId::Footstep, 0.5f);
                    }
                } else {
                    g_stepAccum = 0.0f;
                }
            }
            // Arena bounds.
            glm::vec3 p = g_player.position();
            p.x = std::clamp(p.x, -22.f, 22.f);
            p.z = std::clamp(p.z, -22.f, 22.f);
            g_player.setPosition(p);
        }
        (void)step.Alpha();

        // --- Particles: ambient embers/motes + simulation -------------------
        {
            const float fdt = static_cast<float>(dt);
            // Bonfire cinders: steady trickle rising from the fire pit.
            g_particles.emitContinuously(glm::vec3{0.f, 0.75f, 0.f}, 14.0f, fdt,
                                         1.6f, 0.09f, MaterialId::Ember,
                                         gf::game::ParticleKind::Ember, g_emberAccum);
            // Rune-ring motes: slow magic sparks drifting off the inner ring.
            g_particles.emitContinuously(glm::vec3{6.f, 0.3f, 0.f}, 3.0f, fdt,
                                         2.2f, 0.07f, MaterialId::Magic,
                                         gf::game::ParticleKind::Mote, g_moteAccum, 5.5f);
            g_particles.update(fdt, elapsed);
        }

        // --- Render ----------------------------------------------------------
        // Keep the avatar under the camera target: translate the template and
        // re-upload dynamic meshes (player + dummy + particles, ~250 tris).
        {
            // Player: rotate the clean template by facing yaw, squash while
            // rolling, then translate to the FSM position.
            Mesh playerMesh = playerTemplate;
            const float squash = g_player.rollSquash();
            const float yScale = 1.0f - 0.35f * squash;
            const float playerCy = std::cos(g_player.yaw());
            const float playerSy = std::sin(g_player.yaw());
            for (auto& v : playerMesh.Vertices) {
                const glm::vec3 p = v.Position;
                v.Position = glm::vec3{playerCy * p.x - playerSy * p.z, p.y * yScale, playerSy * p.x + playerCy * p.z}
                           + g_player.position();
            }
            // Dummy: translate to its position; flash Magic material while
            // hit or dead so the ASCII pass pops it.
            Mesh dummyMesh = dummyTemplate;
            const bool dummyFlash = g_dummy.flashFrames() > 0 || !g_dummy.alive();
            for (auto& v : dummyMesh.Vertices) {
                v.Position += g_dummy.position();
                if (dummyFlash) v.Material = MaterialId::Magic;
            }
            // Particles: camera-facing billboards merged into the dynamic mesh.
            Mesh partMesh;
            const glm::vec3 camRight =
                glm::normalize(glm::cross(front, glm::vec3{0.f, 1.f, 0.f}));
            const glm::vec3 camUp = glm::cross(camRight, front);
            g_particles.buildMesh(camRight, camUp, partMesh);
            // Arcane bolts: glowing octahedron gems in flight.
            Mesh boltMesh;
            g_bolts.buildMesh(boltMesh);
            // Raiders: mannequin silhouettes rotated to their yaw, flesh
            // material, Magic flash while hit-flash frames or dead.
            std::vector<Mesh> dyn;
            dyn.reserve(8);
            dyn.push_back(std::move(playerMesh));
            dyn.push_back(std::move(dummyMesh));
            for (const gf::combat::Raider& r : g_raid) {
                Mesh rm = dummyTemplate;
                const float rcy = std::cos(r.yaw());
                const float rsy = std::sin(r.yaw());
                const bool rflash = r.flashFrames() > 0 || !r.alive();
                for (auto& v : rm.Vertices) {
                    const glm::vec3 p = v.Position;
                    v.Position = glm::vec3{rcy * p.x - rsy * p.z, p.y, rsy * p.x + rcy * p.z}
                               + r.position();
                    v.Material = rflash ? MaterialId::Magic : MaterialId::Flesh;
                }
                dyn.push_back(std::move(rm));
            }
            dyn.push_back(std::move(partMesh));
            dyn.push_back(std::move(boltMesh));
            scene.setDynamicMeshes(std::move(dyn));
            scene.uploadDynamic();
        }
        if (loopIter < 5)
            GF_LOG_INFO("camera", "player=(%.1f, %.1f) target=(%.1f, %.1f) dist=%.1f",
                        g_player.position().x, g_player.position().z,
                        g_camTarget.x, g_camTarget.z, g_camDist);

        const uint32_t imgCount = ctx.imageCount();
        const uint32_t waitIdx = imageAcquired ? currentImage : 0u;
        if (imgCount > 0) {
            // Wait for the previous submit that used this swapchain image.
            const VkFence waitFence = ctx.acquireFence(waitIdx);
            if (vkWaitForFences(ctx.device(), 1, &waitFence, VK_TRUE, 2'000'000'000ull)
                != VK_SUCCESS)
                GF_LOG_ERROR("vulkan", "vkWaitForFences timed out on image %u", waitIdx);
            ctx.resetAcquireFence(waitIdx);

            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: fence waited", loopIter);

            uint32_t acquired = waitIdx;
            const VkResult acq = vkAcquireNextImageKHR(
                ctx.device(), ctx.swapchain(), 2'000'000'000ull,
                ctx.imageAvailableSemaphore(waitIdx), VK_NULL_HANDLE, &acquired);
            if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
                imageAcquired = false;
                ++acquireOutdated;
                if (acquireOutdated % 120 == 1)
                    GF_LOG_WARN("vulkan", "vkAcquireNextImageKHR OUT_OF_DATE x%d — forcing swapchain recreate", acquireOutdated);
                continue; // next frame recreates
            }
            if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
                GF_LOG_ERROR("vulkan", "vkAcquireNextImageKHR failed: %d", static_cast<int>(acq));
                break;
            }
            currentImage = acquired;
            imageAcquired = true;
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: acquired image %u", loopIter, acquired);

            VkCommandBuffer cb = ctx.commandBuffers()[currentImage];
            vkResetCommandBuffer(cb, 0);
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: cb reset", loopIter);
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "vkBeginCommandBuffer failed");
                break;
            }
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: cb begun", loopIter);

            const glm::mat4 view = glm::lookAt(g_camPos, g_camPos + front,
                                               glm::vec3(0.f, 1.f, 0.f));
            const glm::mat4 proj = glm::perspective(glm::radians(kFovDeg),
                static_cast<float>(newExtent.width) / static_cast<float>(newExtent.height),
                kNearZ, kFarZ);
            scene.setViewProjection(proj * view);
            scene.setCameraPosition(g_camPos);
            // Slow light cycle: the "moon" orbits, warmth swings between
            // ember-warm and cold arcane blue; ambient breathes with it.
            {
                const float la = elapsed * 0.05f;
                const glm::vec3 ldir = glm::normalize(
                    glm::vec3(std::cos(la) * 0.55f, 0.80f, std::sin(la) * 0.55f));
                const float warm = 0.5f + 0.5f * std::sin(la);
                const glm::vec3 lcol = glm::mix(glm::vec3(0.75f, 0.85f, 1.15f),
                                                glm::vec3(1.30f, 1.22f, 1.05f), warm);
                const float amb = 0.22f + 0.08f * warm;
                scene.setLight(ldir, lcol, amb);
            }
            scene.setTime(elapsed);

            // Planar reflection: mirror the view across the water plane
            // (y = -0.55) and render the mirrored statics into the half-res
            // target the water shader samples.
            {
                constexpr float kWaterY = -0.55f;
                // T(0,y0,0) * S(1,-1,1) * T(0,-y0,0), built by hand:
                // y' = -y + 2*y0.
                glm::mat4 mirror(1.0f);
                mirror[1][1] = -1.0f;
                mirror[1][3] = 2.0f * kWaterY;
                scene.setMirrorViewProjection(proj * view * mirror);
            }
            // A/B perf switch: GF_NO_REFL=1 skips the mirror pass.
            if (!std::getenv("GF_NO_REFL")) {
                scene.recordReflection(cb, currentImage);
            }

            scene.recordScene(cb, currentImage);
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: recorded scene", loopIter);

            // ASCII pass: the screen grid step is FIXED. Scaling cellSize with
            // camera zoom made every glyph slide radially away from the screen
            // corner on each zoom tick (the "wave crawl" bug). Zoom LOD is now
            // carried by zoomLod in the shader (density/detail only).
            // Cells still scale with swapchain resolution so glyphs stay
            // physically legible on high-DPI / 4K displays.
            const float resScale = std::max(1.0f, ctx.swapchainExtent().height / 1080.0f);
            const float cellH = 20.0f * resScale;
            ascii.setCellSize(cellH * 0.5f, cellH);
            ascii.setZoomLod(g_camDist / 26.0f);
            ascii.setTime(elapsed);
            ascii.setDebugMode(g_showScene); // TEMP DEBUG: pad1 -> raw scene
            ascii.record(cb, currentImage);
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: recorded ascii", loopIter);

            // --- HUD overlay on top of the ASCII output -------------------
            if (g_hud.valid()) {
                g_hud.newFrame();
                gf::ui::HudData hd;
                hd.hp = g_player.hp();
                hd.stamina = g_player.stamina();
                hd.dummyHp = g_dummy.hp();
                hd.stateName = gf::game::toString(g_player.state());
                hd.locked = g_lockOn;
                hd.fps = g_fps;
                hd.combo = g_player.comboIndex();
                g_hud.beginDraw(cb, currentImage);
                g_hud.drawHud(hd);
                g_hud.endDraw(cb);
            }

            if (vkEndCommandBuffer(cb) != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "vkEndCommandBuffer failed");
                break;
            }

            VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = 1;
            const VkSemaphore imgAvail = ctx.imageAvailableSemaphore(currentImage);
            si.pWaitSemaphores = &imgAvail;
            si.pWaitDstStageMask = &waitStage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cb;
            si.signalSemaphoreCount = 1;
            const VkSemaphore renderDone = ctx.renderFinishedSemaphore(currentImage);
            si.pSignalSemaphores = &renderDone;
            {
                const VkResult subR = vkQueueSubmit(ctx.graphicsQueue(), 1, &si,
                                                    ctx.acquireFence(currentImage));
                if (subR != VK_SUCCESS) {
                    GF_LOG_ERROR("vulkan", "vkQueueSubmit failed: %d", (int)subR);
                    break;
                }
            }
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: submitted", loopIter);

            // TEMP DEBUG: one-shot HDR dump (GF_DUMP_HDR=path) to inspect the
            // offscreen target contents directly.
            if (loopIter == 90) {
                if (const char* hdrDumpPath = std::getenv("GF_DUMP_HDR")) {
                    vkDeviceWaitIdle(ctx.device());
                    scene.dumpHDR(hdrDumpPath);
                }
                // TEMP DEBUG: one-shot post-ASCII swapchain dump.
                if (const char* asciiDumpPath = std::getenv("GF_DUMP_ASCII")) {
                    dumpSwapchainFrame(currentImage, ctx.swapchainExtent(),
                                       ctx.surfaceFormat().format, asciiDumpPath);
                }
            }

            const VkSwapchainKHR sc = ctx.swapchain();
            VkPresentInfoKHR present{};
            present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            present.waitSemaphoreCount = 1;
            const VkSemaphore presentDone = ctx.renderFinishedSemaphore(currentImage);
            present.pWaitSemaphores = &presentDone;
            present.swapchainCount = 1;
            present.pSwapchains = &sc;
            present.pImageIndices = &currentImage;
            const VkResult pr = vkQueuePresentKHR(ctx.graphicsQueue(), &present);
            if (loopIter < 20) GF_LOG_INFO("trace", "iter %d: present returned %d", loopIter, (int)pr);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
                imageAcquired = false; // recreate next frame
            } else if (pr != VK_SUCCESS) {
                GF_LOG_ERROR("vulkan", "vkQueuePresentKHR failed: %d", static_cast<int>(pr));
                break;
            }
        }

        // --- Frame pacing: MAILBOX present never blocks, so cap at ~60 FPS.
        // Hybrid spin+sleep: spin for the last 2ms (precision), sleep before that.
        {
            constexpr double kTargetDt = 1.0 / 60.0;
            const double spent = std::chrono::duration<double>(clock::now() - now).count();
            const double remain = kTargetDt - spent;
            if (remain > 0.002) {
                std::this_thread::sleep_for(std::chrono::duration<double>(remain - 0.002));
            }
            const auto wake = now + std::chrono::duration<double>(kTargetDt);
            while (std::chrono::duration<double>(clock::now() - wake).count() < 0.0) {
                std::this_thread::yield();
            }
        }

        ++frames;
        ++loopIter;
        if (g_frameLimit > 0 && loopIter >= g_frameLimit) {
            GF_LOG_INFO("boot", "GF_FRAMES=%d reached, exiting", g_frameLimit);
            running = false;
            break;
        }
        if (loopIter % 300 == 0)
            GF_LOG_INFO("perf", "loop alive: iter=%d frames=%d acquireOutdated=%d", loopIter, frames, acquireOutdated);
        fpsAccum += dt;
        if (fpsAccum >= 1.0) {
            g_fps = static_cast<float>(frames / fpsAccum);
            GF_LOG_INFO("perf", "fps=%.1f", g_fps);
            frames = 0;
            fpsAccum = 0.0;
        }
    }

    GF_LOG_INFO("boot", "Shutting down");
    g_audio.shutdown();
    g_hud.shutdown();
    ascii.shutdown();
    scene.shutdown();
    ctx.shutdown();
    window.destroyVulkanSurface();
    window.destroy();
    return 0;
}
