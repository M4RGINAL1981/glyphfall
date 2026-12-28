// Raider.hpp — a low-poly raider enemy with a compact combat FSM.
//
// Raiders spawn on the pillar ring, chase the player once aggroed, swing on
// approach (parryable), take damage/knockback from player HitEvents and fall
// over when killed, respawning at their spawn point after a while. Position,
// yaw and hp are owned here; main.cpp feeds HitEvents and reads the state for
// the render layer and audio edges.
#pragma once

#include "game/PlayerController.hpp" // HitEvent

#include <glm/glm.hpp>

namespace glyphfall::combat {

class Raider {
public:
  void reset(const glm::vec3& spawn, float yaw);

  // Advance one fixed 60 Hz step. `playerPos` drives chase/attack; while the
  // player has i-frames the raider backs off instead of swinging into them.
  void update(float dt, const glm::vec3& playerPos, bool playerIFrames);

  // Resolve one player hit. Returns true when it connected (sphere test on
  // the HitEvent against this raider).
  bool takeHit(const game::HitEvent& hit);

  // True exactly once on the swing frame that connects; main.cpp consumes it
  // and decides parry-vs-damage through PlayerController.
  bool consumeAttackHit();

  const glm::vec3& position() const { return m_pos; }
  float yaw() const { return m_yaw; }
  float hp() const { return m_hp; }
  bool alive() const { return m_state != State::Dead; }
  int flashFrames() const { return m_flash; }
  bool attacking() const { return m_state == State::Windup || m_state == State::Swing; }

  // Parried swing: long stagger, no damage this cycle.
  void staggered();

  enum class State { Idle, Chase, Windup, Swing, Recover, Stagger, Dead };

private:
  glm::vec3 m_pos{0.0f};
  glm::vec3 m_spawn{0.0f};
  float m_yaw = 0.0f;
  float m_hp = 60.0f;
  static constexpr float kHpMax = 60.0f;
  static constexpr float kAggroRange = 16.0f;
  static constexpr float kAttackRange = 2.1f;
  static constexpr float kSpeed = 3.4f;
  int m_flash = 0;
  int m_respawn = 0;
  int m_attackCooldown = 0;
  int m_stateFrame = 0;
  bool m_pendingAttack = false;
  glm::vec3 m_velocity{0.0f}; // knockback, decays in update()
  State m_state = State::Idle;
};

} // namespace glyphfall::combat
