// Raider.cpp — see Raider.hpp.
#include "combat/Raider.hpp"

#include <algorithm>
#include <cmath>

namespace glyphfall::combat {

namespace {
constexpr int kWindupFrames  = 22;  // telegraph before a swing
constexpr int kSwingFrames   = 6;   // active window
constexpr int kRecoverFrames = 26;  // cooldown after a swing
constexpr int kStaggerFrames = 34;  // stun after a parry / heavy hit
constexpr int kRespawnFrames = 600; // ~10 s at 60 Hz
constexpr int kAttackCooldown= 40;  // frames between swings
constexpr float kSwingRange  = 2.4f;
constexpr float kWobbleFreq  = 1.7f;
constexpr float kIFrameBackoff = 0.55f; // extra speed away during player i-frames
} // namespace

void Raider::reset(const glm::vec3& spawn, float yaw) {
  m_spawn = spawn;
  m_pos = spawn;
  m_yaw = yaw;
  m_hp = kHpMax;
  m_state = State::Idle;
  m_stateFrame = 0;
  m_flash = 0;
  m_respawn = 0;
  m_attackCooldown = 0;
  m_pendingAttack = false;
  m_velocity = {0.0f, 0.0f, 0.0f};
}

void Raider::update(float dt, const glm::vec3& playerPos, bool playerIFrames) {
  ++m_stateFrame;
  if (m_flash > 0) --m_flash;
  if (m_attackCooldown > 0) --m_attackCooldown;

  const glm::vec3 toPlayer = playerPos - m_pos;
  const float dist = glm::length(glm::vec3(toPlayer.x, 0.0f, toPlayer.z));
  const glm::vec3 flat = dist > 0.001f
      ? glm::vec3(toPlayer.x, 0.0f, toPlayer.z) / dist
      : glm::vec3(0.0f, 0.0f, 1.0f);

  switch (m_state) {
    case State::Idle:
      if (dist < kAggroRange) {
        m_state = State::Chase;
        m_stateFrame = 0;
      }
      break;

    case State::Chase: {
      if (dist > 0.001f) {
        // Slight strafing wobble so raiders do not walk like robots.
        const float w = std::sin(static_cast<float>(m_stateFrame) * kWobbleFreq * 0.1f);
        const glm::vec3 side{-flat.z, 0.0f, flat.x};
        const glm::vec3 vel = glm::normalize(flat + side * (0.25f * w)) * kSpeed;
        m_pos += vel * dt;
        m_yaw = std::atan2(flat.x, flat.z);
      }
      if (dist < kAttackRange) {
        m_state = State::Windup;
        m_stateFrame = 0;
      }
      break;
    }

    case State::Windup: {
      // Creep toward the player during the telegraph; back off if the player
      // is mid i-frame roll so the swing does not eat invulnerability frames.
      const float creep = playerIFrames ? -kSpeed * kIFrameBackoff : kSpeed * 0.4f;
      if (dist > 0.001f) {
        m_pos += flat * creep * dt;
        m_yaw = std::atan2(flat.x, flat.z);
      }
      if (m_stateFrame >= kWindupFrames) {
        m_state = State::Swing;
        m_stateFrame = 0;
        m_pendingAttack = (dist < kSwingRange) && !playerIFrames;
      }
      break;
    }

    case State::Swing:
      if (m_stateFrame >= kSwingFrames) {
        m_state = State::Recover;
        m_stateFrame = 0;
        m_attackCooldown = kAttackCooldown;
      }
      break;

    case State::Recover:
      if (m_stateFrame >= kRecoverFrames || m_attackCooldown == 0) {
        m_state = (dist < kAttackRange) ? State::Windup : State::Chase;
        m_stateFrame = 0;
      }
      break;

    case State::Stagger:
      if (m_stateFrame >= kStaggerFrames) {
        m_state = State::Chase;
        m_stateFrame = 0;
      }
      break;

    case State::Dead:
      if (++m_respawn >= kRespawnFrames) reset(m_spawn, m_yaw);
      break;
  }

  // Knockback decay, shared by every living state.
  if (glm::length(m_velocity) > 0.001f) {
    m_pos += m_velocity * dt;
    m_velocity *= 0.82f;
  }
  // Keep raiders on the arena floor.
  m_pos.x = std::clamp(m_pos.x, -21.0f, 21.0f);
  m_pos.z = std::clamp(m_pos.z, -21.0f, 21.0f);
}

bool Raider::takeHit(const game::HitEvent& hit) {
  if (m_state == State::Dead) return false;
  const float reach = hit.radius + 0.6f;
  const glm::vec3 d = m_pos - hit.origin;
  if (glm::length(glm::vec3(d.x, 0.0f, d.z)) > reach) return false;

  m_hp -= hit.damage;
  m_flash = 6;
  const glm::vec3 dir = glm::length(glm::vec3(d.x, 0.0f, d.z)) > 0.001f
      ? glm::normalize(glm::vec3(d.x, 0.0f, d.z))
      : glm::vec3(0.0f, 0.0f, 1.0f);
  m_velocity += dir * hit.knockback;
  if (m_hp <= 0.0f) {
    m_hp = 0.0f;
    m_state = State::Dead;
    m_stateFrame = 0;
    m_respawn = 0;
    m_pendingAttack = false;
    m_velocity = {0.0f, 0.0f, 0.0f};
  } else {
    // Interrupt whatever it was doing; hits should feel like they matter.
    m_state = State::Stagger;
    m_stateFrame = 0;
    m_pendingAttack = false;
  }
  return true;
}

void Raider::staggered() {
  m_state = State::Stagger;
  m_stateFrame = 0;
  m_pendingAttack = false;
  m_attackCooldown = kAttackCooldown;
  const glm::vec3 back{-std::sin(m_yaw), 0.0f, -std::cos(m_yaw)};
  m_velocity += back * 6.0f;
}

bool Raider::consumeAttackHit() {
  if (!m_pendingAttack) return false;
  m_pendingAttack = false;
  return true;
}

} // namespace glyphfall::combat
