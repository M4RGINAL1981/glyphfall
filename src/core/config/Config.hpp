// Config.hpp —load/save of runtime settings with safe defaults.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace glyphfall::core {

struct WindowConfig {
  std::string title = "Glyphfall";
  int width = 1600;
  int height = 900;
  bool fullscreen = false;
  bool vsync = true;
};

struct RenderConfig {
  bool hdrOffscreen = true;
  float hdrExposure = 1.0f;
  float asciiCellWidth = 10.0f;   // pixels per glyph cell
  float asciiCellHeight = 20.0f;
  int maxGlyphs = 24;            // ramp density tiers
  float lodNearDistance = 8.0f;  // full-rate glyphs closer than this
  float lodFarDistance = 40.0f;  // coarser glyphs beyond this
  bool waterReflections = true;
};

struct InputBinding {
  std::string action;   // "move_forward", "attack", "dodge", ...
  int keycode = 0;      // SDL_SCANCODE_*
  int button = -1;      // SDL_GAMECONTROLLER_BUTTON_* or -1
};

struct CombatConfig {
  float maxHealth = 100.0f;
  float maxStamina = 100.0f;
  float staminaRegenPerSec = 22.0f;
  float staminaRegenDelay = 0.6f;
  float rollCost = 25.0f;
  float sprintCostPerSec = 12.0f;
  float lightAttackCost = 18.0f;
  float heavyAttackCost = 32.0f;
  float parryWindow = 0.2f;      // seconds after press
  float rollIFramesStart = 0.1f;
  float rollIFramesEnd = 0.45f;
  float flasks = 3;
};

struct Config {
  WindowConfig window;
  RenderConfig render;
  CombatConfig combat;
  std::vector<InputBinding> bindings;

  static Config Load(const std::filesystem::path& path);
  bool Save(const std::filesystem::path& path) const;

  // Default bindings matching the design doc (WASD/Shift/Space/LMB/Ctrl/E/RMB/Q).
  static std::vector<InputBinding> DefaultBindings();
};

} // namespace glyphfall::core
