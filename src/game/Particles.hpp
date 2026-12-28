// Particles.hpp — lightweight CPU particle system for the vertical slice.
//
// Billboarded quads merged into the dynamic scene mesh each frame, so the
// existing ASCII pass renders them for free (no new pipeline, no textures).
// Three kinds cover the slice's FX needs: embers (bonfire, buoyant + wobble),
// sparks (combat hits, gravity + drag) and motes (rune-ring magic, slow rise).
//
// Everything is world-space; the caller bakes camera-facing billboards via
// buildMesh(cameraRight, cameraUp) right before handing the mesh to
// ScenePass::setDynamicMeshes().
#pragma once

#include <assets/MeshData.hpp>
#include <glm/glm.hpp>

#include <cstddef>
#include <vector>

namespace glyphfall::game {

enum class ParticleKind : uint8_t {
  Ember = 0,  // buoyant rise, lateral wobble, shrinks with life
  Spark = 1, // gravity + drag, fast shrink (combat impacts)
  Mote = 2,   // slow magical rise, gentle breath (rune rings)
};

struct Particle {
  glm::vec3 pos{0.0f};
  glm::vec3 vel{0.0f};
  float life = 0.0f;
  float maxLife = 1.0f;
  float size = 0.1f;
  float seed = 0.0f;
  assets::MaterialId material = assets::MaterialId::Magic;
  ParticleKind kind = ParticleKind::Ember;
  bool alive = false;
};

class ParticleSystem {
public:
  ParticleSystem() = default;

  // One-shot burst (combat sparks, bonfire puffs).
  void burst(const glm::vec3& center, std::size_t count, float speed,
             float spread, float life, float size,
             assets::MaterialId mat, ParticleKind kind);

  // Continuous emitter with an accumulator the caller advances by dt.
  // Returns nothing; call emitContinuously() every frame with the rate.
  void emitContinuously(const glm::vec3& center, float rate, float dt,
                        float life, float size,
                        assets::MaterialId mat, ParticleKind kind,
                        float& accumulator, float spread = 0.25f);

  void update(float dt, float time);

  // Builds camera-facing billboard quads into `out` (cleared first).
  void buildMesh(const glm::vec3& cameraRight, const glm::vec3& cameraUp,
                 assets::Mesh& out) const;

  [[nodiscard]] std::size_t aliveCount() const noexcept { return m_alive; }

private:
  static constexpr std::size_t kMax = 512;
  std::vector<Particle> m_parts;
  std::size_t m_alive = 0;

  Particle& allocSlot();
};

} // namespace glyphfall::game
