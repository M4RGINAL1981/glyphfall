// DummyCombatant.cpp — see header.
#include "combat/DummyCombatant.hpp"

#include "core/logging/Logger.hpp"

#include <algorithm>

namespace glyphfall::combat {

void DummyCombatant::reset(const glm::vec3& spawn) {
  m_pos = spawn;
  m_spawn = spawn;
  m_hp = kHpMax;
  m_flash = 0;
  m_respawn = 0;
  m_state = State::Idle;
  m_stateFrame = 0;
  m_counterQueued = false;
  m_pendingCounter = false;
  m_velocity = {0.0f, 0.0f, 0.0f};
}

void DummyCombatant::parried() {
  m_state = State::Idle;
  m_stateFrame = 0;
  m_stagger = 60; // 1 s open for the riposte
  const glm::vec3 push{0.0f, 0.0f, 1.0f};
  m_velocity += push * 6.0f;
  GF_LOG_INFO("combat", "dummy parried — staggered 1s");
}

bool DummyCombatant::consumeCounterHit() {
  const bool v = m_pendingCounter;
  m_pendingCounter = false;
  return v;
}

bool DummyCombatant::takeHit(const game::HitEvent& hit) {
  if (!hit.valid || m_state == State::Dead) return false;
  glm::vec3 d = m_pos - hit.origin;
  d.y = 0.0f;
  if (glm::length(d) > hit.radius + 0.6f) return false; // 0.6 m body radius

  m_hp = std::max(0.0f, m_hp - hit.damage);
  m_flash = 6; // ~0.1 s magic flash
  const glm::vec3 kbDir = glm::length(d) > 0.001f ? glm::normalize(d)
                                                  : glm::vec3(0.0f, 0.0f, 1.0f);
  m_velocity += kbDir * hit.knockback * 3.0f;
  GF_LOG_INFO("combat", "dummy hit for %.0f (hp=%.0f)", hit.damage, m_hp);

  if (m_hp <= 0.0f) {
    m_state = State::Dead;
    m_stateFrame = 0;
    m_respawn = 180; // 3 s
    GF_LOG_WARN("combat", "dummy destroyed — respawn in 3s");
    return true;
  }
  // Getting hit interrupts whatever the dummy was doing.
  m_state = State::Idle;
  m_stateFrame = 0;
  return true;
}

void DummyCombatant::update(float dt, const glm::vec3& playerPos, bool playerIFrames) {
  (void)dt; // fixed step: frame counts are the timing source
  m_stateFrame++;
  if (m_flash > 0) m_flash--;
  if (m_stagger > 0) {
    m_stagger--;
    m_pos += m_velocity * dt;
    m_velocity *= 0.82f;
    return; // stunned: no actions this frame
  }

  // Knockback slide with exponential decay.
  m_pos += m_velocity * dt;
  m_velocity *= 0.82f;

  glm::vec3 toPlayer = playerPos - m_pos;
  toPlayer.y = 0.0f;
  const float dist = glm::length(toPlayer);

  switch (m_state) {
    case State::Idle:
      // Counter-attack when the player lingers inside reach (and is not
      // rolling through i-frames). Windup 30f, swing 6f, recover 40f.
      if (dist < 2.6f && !playerIFrames && !m_counterQueued) {
        m_state = State::Windup;
        m_stateFrame = 0;
        GF_LOG_DEBUG("combat", "dummy windup");
      }
      break;
    case State::Windup:
      if (m_stateFrame >= 30) {
        m_state = State::Swing;
        m_stateFrame = 0;
      }
      break;
    case State::Swing:
      if (m_stateFrame == 1) {
        // Damage on the first swing frame if the player is still in reach.
        if (dist < 2.8f && !playerIFrames) {
          GF_LOG_INFO("combat", "dummy swings at the player");
          m_pendingCounter = true;
        }
      }
      if (m_stateFrame >= 6) {
        m_state = State::Recover;
        m_stateFrame = 0;
      }
      break;
    case State::Recover:
      if (m_stateFrame >= 40) {
        m_counterQueued = false;
        m_state = State::Idle;
        m_stateFrame = 0;
      }
      break;
    case State::Dead:
      if (--m_respawn <= 0) {
        GF_LOG_INFO("combat", "dummy respawn");
        reset(m_spawn);
      }
      break;
  }
}

} // namespace glyphfall::combat
