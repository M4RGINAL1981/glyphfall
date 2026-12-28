// Config.cpp —key=value config persistence with safe defaults.
#include "core/config/Config.hpp"

#include "core/logging/Logger.hpp"

#include <fstream>
#include <sstream>

namespace glyphfall::core {

namespace {

std::string Trim(const std::string& s) {
  const auto b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return {};
  const auto e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

bool ParseBool(const std::string& s, bool def) {
  if (s == "1" || s == "true" || s == "True") return true;
  if (s == "0" || s == "false" || s == "False") return false;
  return def;
}

// Apply one "key = value" line. Unknown keys are ignored (forward compat).
void ApplyKV(Config& cfg, const std::string& key, const std::string& raw) {
  const std::string value = Trim(raw);
  if (key == "window.title")        cfg.window.title = value;
  else if (key == "window.width")   cfg.window.width = std::stoi(value);
  else if (key == "window.height")  cfg.window.height = std::stoi(value);
  else if (key == "window.fullscreen") cfg.window.fullscreen = ParseBool(value, cfg.window.fullscreen);
  else if (key == "window.vsync")   cfg.window.vsync = ParseBool(value, cfg.window.vsync);
  else if (key == "render.hdr_offscreen") cfg.render.hdrOffscreen = ParseBool(value, cfg.render.hdrOffscreen);
  else if (key == "render.hdr_exposure")  cfg.render.hdrExposure = std::stof(value);
  else if (key == "render.cell_width")    cfg.render.asciiCellWidth = std::stof(value);
  else if (key == "render.cell_height")   cfg.render.asciiCellHeight = std::stof(value);
  else if (key == "render.max_glyphs")    cfg.render.maxGlyphs = std::stoi(value);
  else if (key == "render.lod_near")      cfg.render.lodNearDistance = std::stof(value);
  else if (key == "render.lod_far")       cfg.render.lodFarDistance = std::stof(value);
  else if (key == "render.water_reflections") cfg.render.waterReflections = ParseBool(value, cfg.render.waterReflections);
  else if (key == "combat.max_health")    cfg.combat.maxHealth = std::stof(value);
  else if (key == "combat.max_stamina")   cfg.combat.maxStamina = std::stof(value);
  else if (key == "combat.stamina_regen") cfg.combat.staminaRegenPerSec = std::stof(value);
  else if (key == "combat.roll_cost")     cfg.combat.rollCost = std::stof(value);
  else if (key == "combat.parry_window")  cfg.combat.parryWindow = std::stof(value);
}

} // namespace

std::vector<InputBinding> Config::DefaultBindings() {
  return {
    {"move_forward", 26, -1},  // W
    {"move_back",    22, -1},  // S
    {"move_left",    4,  -1},  // A
    {"move_right",   7,  -1},  // D
    {"sprint",       225,-1},  // LShift
    {"dodge",        44, -1},  // Space
    {"attack",       -1, 0},   // mouse left (button 0); Ctrl bound in Input fallback
    {"parry",        224,-1},  // RCtrl
    {"interact",     8,  -1},  // E
    {"lock_on",      -1, 2},   // mouse right (button 2); Q fallback in Input
  };
}

Config Config::Load(const std::filesystem::path& path) {
  Config cfg;
  cfg.bindings = DefaultBindings();

  std::ifstream in(path);
  if (!in) {
    GF_LOG_INFO("Config", "No config at %s, using defaults", path.string().c_str());
    return cfg;
  }

  std::string line;
  int lineNo = 0;
  while (std::getline(in, line)) {
    ++lineNo;
    const std::string t = Trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    const auto eq = t.find('=');
    if (eq == std::string::npos) {
      GF_LOG_WARN("Config", "%s:%d: malformed line ignored", path.string().c_str(), lineNo);
      continue;
    }
    try {
      ApplyKV(cfg, Trim(t.substr(0, eq)), t.substr(eq + 1));
    } catch (const std::exception& e) {
      GF_LOG_WARN("Config", "%s:%d: bad value (%s), key kept default", path.string().c_str(), lineNo, e.what());
    }
  }
  GF_LOG_INFO("Config", "Loaded %s", path.string().c_str());
  return cfg;
}

bool Config::Save(const std::filesystem::path& path) const {
  // Create parent dirs first (e.g. assets/config may not exist on fresh clone).
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  std::ofstream out(path);
  if (!out) {
    GF_LOG_ERROR("Config", "Cannot write %s", path.string().c_str());
    return false;
  }
  out << "# Glyphfall config\n";
  out << "window.title = " << window.title << "\n";
  out << "window.width = " << window.width << "\n";
  out << "window.height = " << window.height << "\n";
  out << "window.fullscreen = " << (window.fullscreen ? 1 : 0) << "\n";
  out << "window.vsync = " << (window.vsync ? 1 : 0) << "\n";
  out << "render.hdr_offscreen = " << (render.hdrOffscreen ? 1 : 0) << "\n";
  out << "render.hdr_exposure = " << render.hdrExposure << "\n";
  out << "render.cell_width = " << render.asciiCellWidth << "\n";
  out << "render.cell_height = " << render.asciiCellHeight << "\n";
  out << "render.max_glyphs = " << render.maxGlyphs << "\n";
  out << "render.lod_near = " << render.lodNearDistance << "\n";
  out << "render.lod_far = " << render.lodFarDistance << "\n";
  out << "render.water_reflections = " << (render.waterReflections ? 1 : 0) << "\n";
  out << "combat.max_health = " << combat.maxHealth << "\n";
  out << "combat.max_stamina = " << combat.maxStamina << "\n";
  out << "combat.stamina_regen = " << combat.staminaRegenPerSec << "\n";
  out << "combat.roll_cost = " << combat.rollCost << "\n";
  out << "combat.parry_window = " << combat.parryWindow << "\n";
  out.flush();
  return out.good();
}

} // namespace glyphfall::core
