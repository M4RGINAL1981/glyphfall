# AGENT.md — Glyphfall

## Сборка
- Windows: `cmd //c reconfigure.bat` (Ninja, Debug, C:), затем `cmd //c build_gf.bat`.
- Кэш `build/` был унаследован от `Z:` — пересоздан на `C:/VSCODE/Glyphfall` (2026-12-29). Не коммитить `build/`.
- CMake defines: `GLYPHFALL_ROOT`, `GLYPHFALL_ASSETS_ROOT`, `GLYPHFALL_SHADERS_ROOT` (CMakeLists.txt:14,127-128) — только относительные пути, `Z:` более нигде нет.
- Шейдеры: `assets/shaders/*.{vert,frag}` -> glslang (tools/glslang) -> `assets/shaders/spv/*.spv`; код грузит из `GLYPHFALL_SHADERS_ROOT "/spv/"`.
- Vulkan SDK отсутствует: генерится `vulkan-1.lib` из `cmake/vulkan.def`.

## Контракты
- `ScenePass` рендер-пасс: main pass + planar water reflection (mirrored statics -> half-res HDR target, fresnel+ripple).
- Reflection-дескрипторы: 2 сета/кадр (main + reflection), UBO + combined image sampler; пул в `VulkanContext::createDescriptorPool` (UBO 128, CIS 128, sampled 64, sampler 64, storage 32, maxSets 128, FREE_BIT).
- Shutdown-порядок: `VulkanContext::shutdown()` — guard `if (!m_device) return`, затем waitIdle -> pool -> sync -> cmdbuffers -> swapchain -> messenger -> device -> instance. Все destroy в `ScenePass`/отдельных ресурсах за null-guard'ами.

## Закрытые баги
- (2026-12-29) `ScenePass::updateReflectionDescriptors()` — пустые descriptor writes (UB) + малый descriptorPool. Починено: полные writes (UB+info image+sampler) для main и reflection сетов; пул расширен в VulkanContext.cpp.
- (2026-12-29) `Z://` пути в кэше сборки — переконфигурация build/ на C:.
- Проверено: `vkDestroyFramebuffer` на невалидном device — все вызовы за null-guard'ами (ScenePass.cpp:109 shutdown, destroyReflectionTargets, destroyOffscreenTargets); в текущем коде проблемы нет.

## Smoke-тест
- `build/bin/glyphfall.exe` — 15s прогон: 0 ERROR/WARNING, swapchain 1600x900, reflection geometry uploaded (13 draws, 3852 verts). Лог: `smoke.log`.

## Чеклист (текущий)
- [x] 1. Путь/сборка scene.vert.spv / scene.frag.spv (Z:// убран, spv свежие)
- [x] 2. Порядок shutdown/очистки Vulkan при ошибке init
- [x] 3. updateReflectionDescriptors() + descriptorPool расширен
- [ ] (следующий шаг задаёт пользователь)


## ASCII-этап (2026-12-29, текущий)
- `ascii.frag`: ghost-слой отключён (закомментирован `mask = max(mask, g)`); `organicParams()` урезан (rotAmp <= 0.50 рад, offAmp <= 0.15); пересвет MAGIC/EMBER снижен (*1.05 / *1.15, без `lum*1.8+0.25`).
- Dump-хуки: `GF_DUMP_HDR=<path>` (PPM после tonemap в ScenePass.cpp ~2038), `GF_DUMP_ASCII` (дамп свопчейна), `GF_FRAMES=N` (авто-выход), `GF_SHOW_F3=1`, `GF_CAM_FREE=1` + `GF_CAM_*` env.
- Проверено: F3-дамп (`dump_f3.hdr` -> `screenshot_f3_scene.png`) — башня, рунное кольцо, колонны, пол видны; ASCII-дамп (`screenshot_ascii_scene.png`) — сетка читаемых символов, без белых квадратов.
- HUD: дампы `hud_bl.png` / `hud_tr.png` сняты, видимость подтверждена.
