// PlayerController.hpp — third-person player FSM for Glyphfall.
//
// A compact Dark-Souls-style state machine running on the fixed 60 Hz
// simulation step: Idle/Run (walk + sprint), Roll (invincibility frames,
// stamina cost), Attack (3-hit combo with startup/active/recovery frame
// data and a combo window), Stagger and Dead (respawn timer).
//
// The controller owns position, facing yaw, stamina and hp. It never
// touches rendering or input devices: main.cpp feeds it an `InputFrame`
// snapshot and receives `HitEvent`s during attack active frames.
#pragma once

#include <glm/glm.hpp>

#include <cstdint>

namespace glyphfall::game {

// Per-step input snapshot, prepared by the game loop.
struct InputFrame {
  glm::vec3 moveDir{0.0f};    // world-space XZ movement direction, length <= 1
  bool sprint = false;         // held
  bool dodgePressed = false;   // edge-triggered (already buffered)
  bool attackPressed = false;  // edge-triggered (already buffered)
  bool parryPressed = false;   // edge-triggered (already buffered)
  bool lockPressed = false;    // toggle lock-on this step
  glm::vec3 lockDir{0.0f, 0.0f, -1.0f}; // unit XZ dir toward lock target
};

// One melee hit resolved on an attack active frame.
struct HitEvent {
  glm::vec3 origin{0.0f}; // world-space hit centre
  float radius = 2.0f;
  float damage = 0.0f;
  float knockback = 0.0f;
  bool valid = false;
};

enum class PlayerState : int { Idle = 0, Run, Roll, Attack, Stagger, Dead };

inline const char* toString(PlayerState s) {
  switch (s) {
    case PlayerState::Idle: return "Idle";
    case PlayerState::Run: return "Run";
    case PlayerState::Roll: return "Roll";
    case PlayerState::Attack: return "Attack";
    case PlayerState::Stagger: return "Stagger";
    case PlayerState::Dead: return "Dead";
  }
  return "?";
}

class PlayerController {
public:
  static constexpr float kFixedDt = 1.0f / 60.0f;

  void reset(const glm::vec3& spawn);

  // Advance one fixed step; returns a HitEvent when this step lands a hit.
  HitEvent step(const InputFrame& in);

  // External damage (blocked/ignored while rolling through i-frames).
  void takeDamage(float amount);

  // Parry: a short active window after pressing Parry. When a hit is parried
  // the caller invokes onParrySuccess() to open the riposte window (next
  // attack within ~1.5 s deals double damage).
  bool parryActive() const { return m_parryTimer > 0; }
  void onParrySuccess();

  const glm::vec3& position() const { return m_pos; }
  void setPosition(const glm::vec3& p) { m_pos = p; }
  float yaw() const { return m_yaw; }
  PlayerState state() const { return m_state; }
  float stamina() const { return m_stamina; }
  float hp() const { return m_hp; }
  bool iFramesActive() const;

  // Visual helpers for the render layer.
  float rollSquash() const;   // 0..1, mesh squashed while rolling
  float attackProgress() const; // 0..1 through the current swing
  int   comboIndex() const { return m_combo; }

private:
  // Frame-data tables (frames at 60 Hz).
  static constexpr int kRollFrames = 26;
  static constexpr int kRollIFrameStart = 3;
  static constexpr int kRollIFrameEnd = 19;
  static constexpr int kAttackStartup = 8;
  static constexpr int kAttackActive = 6;
  static constexpr int kAttackRecovery = 18;
  static constexpr int kComboWindow = 22; // frames after active to chain next
  static constexpr float kWalkSpeed = 6.0f;
  static constexpr float kSprintSpeed = 10.8f;
  static constexpr float kRollSpeed = 13.0f;
  static constexpr float kStaminaMax = 100.0f;
  static constexpr float kStaminaRegen = 22.0f;
  static constexpr float kSprintDrain = 9.0f;
  static constexpr float kRegenDelay = 0.7f;
  static constexpr float kRollCost = 25.0f;
  static constexpr float kHpMax = 100.0f;

  static glm::vec3 attackOrigin(const glm::vec3& pos, float yaw);
  static float attackDamage(int combo);
  static float attackCost(int combo);
  static float attackKnockback(int combo);

  glm::vec3 m_pos{0.0f};
  float m_yaw = 0.0f;
  PlayerState m_state = PlayerState::Idle;
  int m_stateFrame = 0;     // frames spent in current state
  int m_combo = 0;          // current combo index (0..2)
  int m_comboQueued = -1;   // combo requested within the chain window
  bool m_hitLanded = false; // one hit per swing
  float m_stamina = kStaminaMax;
  float m_hp = kHpMax;
  float m_regenTimer = 0.0f;
  int m_parryTimer = 0;   // frames of active parry window left
  int m_riposteTimer = 0; // frames of riposte (double damage) window left
  glm::vec3 m_rollDir{0.0f, 0.0f, -1.0f};
  int m_respawnTimer = 0;
  glm::vec3 m_spawn{0.0f};
  bool m_sprinting = false;
};

} // namespace glyphfall::game
