// ArcaneBolt.cpp — see header. Straight-line flight, sphere hit test,
// low-poly octahedron gem mesh for the dynamic pass.
#include "game/ArcaneBolt.hpp"

#include <cmath>

namespace glyphfall::game {

void ArcaneBoltSystem::spawn(const glm::vec3& pos, const glm::vec3& dir) {
  // Round-robin over the pool: prefer a dead slot, otherwise recycle oldest.
  for (size_t i = 0; i < kMaxBolts; ++i) {
    ArcaneBolt& b = m_bolts[(m_cursor + i) % kMaxBolts];
    if (!b.alive) {
      b.pos   = pos;
      b.vel   = glm::normalize(dir) * kSpeed;
      b.life  = kLife;
      b.alive = true;
      m_cursor = (m_cursor + i + 1) % kMaxBolts;
      return;
    }
  }
}

void ArcaneBoltSystem::update(float dt, const glm::vec3& targetPos,
                              float targetRadius, glm::vec3& outHitPos,
                              bool& outHit) {
  outHit = false;
  for (ArcaneBolt& b : m_bolts) {
    if (!b.alive) continue;
    b.pos += b.vel * dt;
    b.life -= dt;
    if (b.life <= 0.0f) {
      b.alive = false;
      continue;
    }
    // Sphere touch test against the target (dummy chest sphere).
    const float touch = targetRadius + kRadius;
    if (glm::distance(b.pos, targetPos) <= touch) {
      outHitPos  = b.pos;
      outHit     = true;
      b.alive    = false;
      return;  // one hit per update call
    }
  }
}

size_t ArcaneBoltSystem::aliveCount() const noexcept {
  size_t n = 0;
  for (const ArcaneBolt& b : m_bolts) n += b.alive ? 1u : 0u;
  return n;
}

void ArcaneBoltSystem::buildMesh(assets::Mesh& out) const {
  assets::MeshBuilder mb;
  const float r = kRadius;
  for (const ArcaneBolt& b : m_bolts) {
    if (!b.alive) continue;
    const glm::vec3 p = b.pos;
    // Octahedron: 6 vertices, 8 CCW triangles.
    const glm::vec3 px{p.x + r, p.y,     p.z};
    const glm::vec3 nx{p.x - r, p.y,     p.z};
    const glm::vec3 py{p.x,     p.y + r, p.z};
    const glm::vec3 ny{p.x,     p.y - r, p.z};
    const glm::vec3 pz{p.x,     p.y,     p.z + r};
    const glm::vec3 nz{p.x,     p.y,     p.z - r};
    const assets::MaterialId mat = assets::MaterialId::Magic;
    // +x/-x/+z/-z caps, CCW seen from outside.
    mb.AddTriangle(px, py, pz, mat);
    mb.AddTriangle(px, pz, ny, mat);
    mb.AddTriangle(px, nz, py, mat);
    mb.AddTriangle(px, ny, nz, mat);
    mb.AddTriangle(nx, pz, py, mat);
    mb.AddTriangle(nx, py, nz, mat);
    mb.AddTriangle(nx, nz, ny, mat);
    mb.AddTriangle(nx, ny, pz, mat);
  }
  out = std::move(mb).Finish();
}

}  // namespace glyphfall::game
