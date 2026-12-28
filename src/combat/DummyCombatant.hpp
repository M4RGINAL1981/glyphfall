// DummyCombatant.hpp — training dummy the player can hit and that hits back.
//
// Minimal combat target for the vertical slice: hp, hit reaction (flash +
// knockback), slow counter-attack when the player stands inside its reach,
// and a respawn timer after death. Position/hp are owned here; main.cpp
// feeds it HitEvents from the PlayerController and reads the state for the
// render layer.
#pragma once

#include "game/PlayerController.hpp" // HitEvent

#include <glm/glm.hpp>

namespace glyphfall::combat {

class DummyCombatant {
public:
  void reset(const glm::vec3& spawn);

  // Advance one fixed 60 Hz step. `playerPos` drives the counter-attack.
  void update(float dt, const glm::vec3& playerPos, bool playerIFrames);

  // Resolve one player hit against the dummy. Returns true if it connected.
  bool takeHit(const game::HitEvent& hit);

  const glm::vec3& position() const { return m_pos; }
  float hp() const { return m_hp; }
  bool alive() const { return m_state != State::Dead; }
  int flashFrames() const { return m_flash; }
  bool attacking() const { return m_state == State::Windup || m_state == State::Swing; }

  // The dummy's swing was parried: long stagger, big pushback, no damage.
  void parried();

  // True exactly once on the swing frame that connects; main.cpp consumes it
  // and applies damage through PlayerController::takeDamage (so i-frames and
  // stagger rules stay in one place).
  bool consumeCounterHit();

  enum class State { Idle, Windup, Swing, Recover, Dead };

private:
  glm::vec3 m_pos{0.0f};
  glm::vec3 m_spawn{0.0f};
  float m_hp = 200.0f;
  static constexpr float kHpMax = 200.0f;
  int m_flash = 0;              // frames of Magic-material hit flash left
  int m_respawn = 0;
  State m_state = State::Idle;
  int m_stateFrame = 0;
  int m_stagger = 0;  // frames stunned after a parry
  bool m_counterQueued = false;
  bool m_pendingCounter = false;
  glm::vec3 m_velocity{0.0f};   // knockback, decays in update()
};

} // namespace glyphfall::combat
