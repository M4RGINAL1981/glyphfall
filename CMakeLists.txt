cmake_minimum_required(VERSION 3.24)
project(Glyphfall VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# --- Paths -------------------------------------------------------------------
set(GLYPHFALL_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(GLYPHFALL_THIRD_PARTY ${GLYPHFALL_ROOT}/third_party)
set(GLYPHFALL_DEPS ${GLYPHFALL_ROOT}/deps)
set(GLYPHFALL_TOOLS ${GLYPHFALL_ROOT}/tools)
set(SDL3_DIR ${GLYPHFALL_DEPS}/SDL3-3.2.10)
set(GLSLANG_EXEC ${GLYPHFALL_TOOLS}/glslang/bin/glslang.exe CACHE FILEPATH "glslang compiler executable")

# --- MSVC settings -----------------------------------------------------------
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus)
  # WORKAROUND: this toolchain hits fatal C1902 (program database manager
  # mismatch) with the default debug flags (/Zi + /FS + /showIncludes under
  # Ninja). /Z7 embeds debug info in the .obj and bypasses mspdbsrv entirely.
  set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} /Z7")
  add_compile_definitions(
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN NOMINMAX
    GLSLANG_VALIDATOR="${GLSLANG_EXEC}"
  )
  add_link_options(/DEBUG:FULL)
endif()

# --- SDL3 (prebuilt binary dependency) ---------------------------------------
add_library(SDL3::SDL3 SHARED IMPORTED GLOBAL)
set_target_properties(SDL3::SDL3 PROPERTIES
  IMPORTED_LOCATION             ${SDL3_DIR}/lib/x64/SDL3.dll
  IMPORTED_IMPLIB               ${SDL3_DIR}/lib/x64/SDL3.lib
  INTERFACE_INCLUDE_DIRECTORIES ${SDL3_DIR}/include
  IMPORTED_RUNTIME_ARTIFACTS    ${SDL3_DIR}/lib/x64/SDL3.dll
)

# --- Vulkan ------------------------------------------------------------------
# Prefer a real SDK if present, otherwise generate the import lib from
# cmake/vulkan.def (works without the SDK for load-time linking only).
find_package(Vulkan QUIET)
if(Vulkan_FOUND)
  set(GLYPHFALL_VULKAN_INCLUDE "")
  set(GLYPHFALL_VULKAN_LIB Vulkan::Vulkan)
else()
  message(STATUS "Vulkan SDK not found: generating vulkan-1.lib from cmake/vulkan.def")
  set(GLYPHFALL_VULKAN_INCLUDE ${GLYPHFALL_THIRD_PARTY}/vulkan-headers/include)
  set(GLYPHFALL_VULKAN_IMPLIB ${CMAKE_CURRENT_BINARY_DIR}/generated/vulkan-1.lib)
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/generated)
  if(NOT EXISTS ${GLYPHFALL_VULKAN_IMPLIB})
    execute_process(
      COMMAND lib /MACHINE:X64 /NOLOGO
              /DEF:${GLYPHFALL_ROOT}/cmake/vulkan.def
              /OUT:${GLYPHFALL_VULKAN_IMPLIB}
      RESULT_VARIABLE _lib_result)
    if(NOT _lib_result EQUAL 0)
      message(FATAL_ERROR "lib.exe failed to generate vulkan-1.lib (run inside VS x64 dev shell)")
    endif()
  endif()
  add_library(vulkan_import STATIC IMPORTED GLOBAL)
  set_target_properties(vulkan_import PROPERTIES
    IMPORTED_LOCATION ${GLYPHFALL_VULKAN_IMPLIB})
  set(GLYPHFALL_VULKAN_LIB vulkan_import)
endif()

# --- Shader compilation helper (used once /assets/shaders is populated) ------
function(glyphfall_compile_shaders)
  # glyphfall_compile_shaders(<target> <shader_dir> <output_dir>)
  # Compiles every .vert/.frag/.comp via glslang into SPIR-V.
  cmake_parse_arguments(ARG "" "TARGET;OUTPUT_DIR" "SOURCES" ${ARGN})
  foreach(src IN LISTS ARG_SOURCES)
    get_filename_component(out ${src} NAME)
    set(dst ${ARG_OUTPUT_DIR}/${out}.spv)
    add_custom_command(
      OUTPUT  ${dst}
      COMMAND ${GLSLANG_EXEC} -V ${src} -o ${dst}
      DEPENDS ${src}
      VERBATIM)
    list(APPEND spvs ${dst})
  endforeach()
  add_custom_target(shaders_${ARG_TARGET} DEPENDS ${spvs})
  add_dependencies(${ARG_TARGET} shaders_${ARG_TARGET})
endfunction()

# --- Core library -------------------------------------------------------------
add_library(glyphfall_core STATIC
  src/core/logging/Logger.cpp
  src/core/time/TimeStep.cpp
  src/core/config/Config.cpp
  src/platform/Window.cpp
  src/platform/Input.cpp
  src/audio/AudioBus.cpp
)

target_include_directories(glyphfall_core PUBLIC src)

add_library(glyphfall_assets STATIC
  src/assets/MeshData.cpp
  src/assets/MeshLoader.cpp
  src/assets/meshes/ProceduralMesh.cpp
  src/world/ChunkGrid.cpp
)

target_include_directories(glyphfall_assets PUBLIC
  src
  ${GLYPHFALL_THIRD_PARTY}/glm
)
target_link_libraries(glyphfall_assets PUBLIC glyphfall_core)
target_include_directories(glyphfall_core PUBLIC
  src
  ${GLYPHFALL_THIRD_PARTY}/glm
  ${GLYPHFALL_THIRD_PARTY}/miniaudio
)
if(GLYPHFALL_VULKAN_INCLUDE)
  target_include_directories(glyphfall_core PUBLIC ${GLYPHFALL_VULKAN_INCLUDE})
endif()
target_compile_definitions(glyphfall_core PUBLIC
  VK_USE_PLATFORM_WIN32_KHR
  _CRT_SECURE_NO_WARNINGS
  GLYPHFALL_ASSETS_ROOT="${GLYPHFALL_ROOT}/assets"
  GLYPHFALL_SHADERS_ROOT="${GLYPHFALL_ROOT}/assets/shaders"
)
target_link_libraries(glyphfall_core PUBLIC
  SDL3::SDL3
  ${GLYPHFALL_VULKAN_LIB}
)

# --- Game logic (player FSM, combat) ------------------------------------------
add_library(glyphfall_game STATIC
  src/game/ArcaneBolt.cpp
  src/game/PlayerController.cpp
  src/game/Particles.cpp
  src/combat/DummyCombatant.cpp
  src/combat/Raider.cpp
)
target_include_directories(glyphfall_game PUBLIC src)
target_link_libraries(glyphfall_game PUBLIC glyphfall_assets)

# --- UI library (Dear ImGui 1.93 + SDL3/Vulkan backends) --------------------
add_library(glyphfall_ui STATIC
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_sdl3.cpp
  third_party/imgui/backends/imgui_impl_vulkan.cpp
  src/ui/HudOverlay.cpp
)
target_include_directories(glyphfall_ui PUBLIC
  src
  third_party/imgui
  third_party/imgui/backends
)
target_link_libraries(glyphfall_ui PUBLIC glyphfall_core SDL3::SDL3)
if(MSVC)
  # Third-party sources: silence warnings, they are not ours to fix.
  target_compile_options(glyphfall_ui PRIVATE /w)
endif()

# --- Render library -----------------------------------------------------------
add_library(glyphfall_render STATIC
  src/render/VulkanContext.cpp
  src/render/ScenePass.cpp
  src/render/AsciiPass.cpp
)

target_link_libraries(glyphfall_render PUBLIC
  glyphfall_core
  ${GLYPHFALL_VULKAN_LIB}
)

if(EXISTS ${GLYPHFALL_ROOT}/src/main.cpp)
  # Console subsystem: `main()` entry point, logger writes to stdout.
  add_executable(glyphfall src/main.cpp)
  target_link_libraries(glyphfall PRIVATE glyphfall_core glyphfall_render glyphfall_assets glyphfall_game glyphfall_ui)
  # Compile scene shaders into assets/shaders/spv before linking the exe.
  glyphfall_compile_shaders(TARGET glyphfall
    SOURCES ${GLYPHFALL_ROOT}/assets/shaders/scene.vert
            ${GLYPHFALL_ROOT}/assets/shaders/scene.frag
            ${GLYPHFALL_ROOT}/assets/shaders/blit.vert
            ${GLYPHFALL_ROOT}/assets/shaders/blit.frag
            ${GLYPHFALL_ROOT}/assets/shaders/ascii.vert
            ${GLYPHFALL_ROOT}/assets/shaders/ascii.frag
    OUTPUT_DIR ${GLYPHFALL_ROOT}/assets/shaders/spv)
  set_target_properties(glyphfall PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  # SDL3.dll lives next to the exe at run time
  add_custom_command(TARGET glyphfall POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${SDL3_DIR}/lib/x64/SDL3.dll $<TARGET_FILE_DIR:glyphfall>)
endif()
