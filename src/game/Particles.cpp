// Particles.cpp — CPU integration + billboard mesh building.
#include "game/Particles.hpp"

#include <cmath>

namespace glyphfall::game {
namespace {
// Deterministic per-particle wobble without storing extra state.
float hash01(float x) {
  float s = std::sin(x * 12.9898f) * 43758.5453f;
  return s - std::floor(s);
}
} // namespace

Particle& ParticleSystem::allocSlot() {
  for (Particle& p : m_parts) {
    if (!p.alive) return p;
  }
  if (m_parts.size() < kMax) {
    m_parts.emplace_back();
    return m_parts.back();
  }
  // Pool full: recycle the oldest (lowest remaining life).
  Particle* oldest = &m_parts[0];
  for (Particle& p : m_parts) {
    if (p.life < oldest->life) oldest = &p;
  }
  return *oldest;
}

void ParticleSystem::burst(const glm::vec3& center, std::size_t count,
                           float speed, float spread, float life, float size,
                           assets::MaterialId mat, ParticleKind kind) {
  for (std::size_t i = 0; i < count; ++i) {
    Particle& p = allocSlot();
    if (!p.alive) ++m_alive;
    p.alive = true;
    p.pos = center;
    // Random direction on a sphere, biased upward for sparks/embers.
    const float a = hash01(float(i) * 1.7f + center.x) * 6.2831853f;
    const float b = (hash01(float(i) * 3.1f + center.z) - 0.5f) * 3.1415926f;
    glm::vec3 dir(std::cos(a) * std::cos(b), std::sin(b) * 0.5f + 0.6f,
                   std::sin(a) * std::cos(b));
    dir = glm::normalize(dir);
    const float sp = speed * (0.6f + 0.8f * hash01(float(i) * 7.3f));
    p.vel = dir * sp + glm::vec3(spread, 0.0f, spread) *
                                     (hash01(float(i) * 5.1f) - 0.5f) * 2.0f;
    p.maxLife = life * (0.7f + 0.6f * hash01(float(i) * 11.3f));
    p.life = p.maxLife;
    p.size = size * (0.7f + 0.6f * hash01(float(i) * 13.7f));
    p.seed = hash01(float(i) * 17.1f) * 6.2831853f;
    p.material = mat;
    p.kind = kind;
  }
}

void ParticleSystem::emitContinuously(const glm::vec3& center, float rate,
                                      float dt, float life, float size,
                                      assets::MaterialId mat, ParticleKind kind,
                                      float& accumulator, float spread) {
  accumulator += rate * dt;
  while (accumulator >= 1.0f) {
    accumulator -= 1.0f;
    Particle& p = allocSlot();
    if (!p.alive) ++m_alive;
    p.alive = true;
    const float ra = hash01(accumulator * 91.7f + center.y) * 6.2831853f;
    const float rr = spread * hash01(accumulator * 53.1f + center.x);
    p.pos = center + glm::vec3(std::cos(ra) * rr, 0.0f, std::sin(ra) * rr);
    p.vel = glm::vec3((hash01(ra) - 0.5f) * 0.3f, 0.6f + 0.5f * hash01(rr),
                      (hash01(ra * 2.0f) - 0.5f) * 0.3f);
    p.maxLife = life * (0.75f + 0.5f * hash01(ra + rr));
    p.life = p.maxLife;
    p.size = size * (0.7f + 0.6f * hash01(ra * 3.0f));
    p.seed = ra;
    p.material = mat;
    p.kind = kind;
  }
}

void ParticleSystem::update(float dt, float time) {
  std::size_t alive = 0;
  for (Particle& p : m_parts) {
    if (!p.alive) continue;
    p.life -= dt;
    if (p.life <= 0.0f) {
      p.alive = false;
      continue;
    }
    ++alive;
    switch (p.kind) {
      case ParticleKind::Ember:
        p.vel.y += 2.4f * dt; // buoyancy
        p.pos.x += std::sin(time * 2.7f + p.seed) * 0.5f * dt;
        p.pos.z += std::cos(time * 2.3f + p.seed * 1.3f) * 0.5f * dt;
        p.vel *= (1.0f - 1.2f * dt);
        break;
      case ParticleKind::Spark:
        p.vel.y -= 9.0f * dt; // gravity
        p.vel *= (1.0f - 2.5f * dt);
        break;
      case ParticleKind::Mote:
        p.vel.y += 0.35f * dt;
        p.pos.x += std::sin(time * 1.1f + p.seed) * 0.25f * dt;
        p.pos.z += std::cos(time * 0.9f + p.seed) * 0.25f * dt;
        p.vel *= (1.0f - 0.6f * dt);
        break;
    }
    p.pos += p.vel * dt;
  }
  m_alive = alive;
}

void ParticleSystem::buildMesh(const glm::vec3& cameraRight,
                               const glm::vec3& cameraUp,
                               assets::Mesh& out) const {
  out.Vertices.clear();
  out.Indices.clear();
  out.Vertices.reserve(m_parts.size() * 4);
  out.Indices.reserve(m_parts.size() * 6);
  const glm::vec3 nrm = glm::normalize(glm::cross(cameraRight, cameraUp));
  for (const Particle& p : m_parts) {
    if (!p.alive) continue;
    const float t = p.life / p.maxLife; // 1 -> 0
    // Embers keep size then fade; sparks shrink hard; motes breathe.
    float s = p.size;
    if (p.kind == ParticleKind::Spark) s *= t;
    else if (p.kind == ParticleKind::Mote) s *= 0.75f + 0.25f * std::sin(t * 6.2831853f + p.seed);
    else s *= 0.4f + 0.6f * t;
    if (s <= 0.0f) continue;
    const std::uint32_t base = static_cast<std::uint32_t>(out.Vertices.size());
    const glm::vec3 r = cameraRight * s;
    const glm::vec3 u = cameraUp * s;
    out.Vertices.push_back({p.pos - r - u, nrm, {0.0f, 0.0f}, p.material});
    out.Vertices.push_back({p.pos + r - u, nrm, {1.0f, 0.0f}, p.material});
    out.Vertices.push_back({p.pos + r + u, nrm, {1.0f, 1.0f}, p.material});
    out.Vertices.push_back({p.pos - r + u, nrm, {0.0f, 1.0f}, p.material});
    out.Indices.insert(out.Indices.end(), {base, base + 1, base + 2,
                                           base, base + 2, base + 3});
  }
}

} // namespace glyphfall::game
