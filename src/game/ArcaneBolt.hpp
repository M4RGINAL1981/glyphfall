// ArcaneBolt.hpp — castable arcane projectile (G key).
//
// A tiny fixed-pool projectile system: bolts fly straight, leave a magic-mote
// trail (emitted by the caller through ParticleSystem) and detonate on contact
// with a target sphere (the training dummy). Rendering is a low-poly
// octahedron gem with the Magic material so the ASCII pass reads it as a
// glowing glyph-bolt.
#pragma once

#include "assets/MeshData.hpp"
#include <glm/glm.hpp>

#include <vector>

namespace glyphfall::game {

struct ArcaneBolt {
  glm::vec3 pos{0.0f, 0.0f, 0.0f};
  glm::vec3 vel{0.0f, 0.0f, 0.0f};
  float life = 0.0f;  // seconds remaining
  bool alive = false;
};

class ArcaneBoltSystem {
public:
  static constexpr size_t kMaxBolts  = 32;
  static constexpr float  kSpeed     = 14.0f;  // m/s
  static constexpr float  kLife      = 1.6f;   // seconds
  static constexpr float  kRadius    = 0.22f;  // gem half-size (mesh + hit)
  static constexpr float  kHitRadius = 0.55f;  // target sphere touch radius

  // Spawn from `pos` along normalized `dir`; reuses a dead slot round-robin.
  void spawn(const glm::vec3& pos, const glm::vec3& dir);

  // Advance all bolts by dt. If one reaches the target sphere, write its
  // position to outHitPos, set outHit = true and kill it (one hit per call).
  void update(float dt, const glm::vec3& targetPos, float targetRadius,
              glm::vec3& outHitPos, bool& outHit);

  const std::vector<ArcaneBolt>& bolts() const noexcept { return m_bolts; }
  size_t aliveCount() const noexcept;

  // World-space octahedron gems for every alive bolt (Magic material),
  // appended into `out` for the dynamic-mesh upload.
  void buildMesh(assets::Mesh& out) const;

private:
  std::vector<ArcaneBolt> m_bolts{kMaxBolts};
  size_t m_cursor = 0;
};

}  // namespace glyphfall::game
