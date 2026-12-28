// PlayerController.cpp — see header. All timers are integer frames at 60 Hz
// so the frame data below is authoritative and reproducible.
#include "game/PlayerController.hpp"

#include "core/logging/Logger.hpp"

#include <glm/gtc/constants.hpp>

#include <algorithm>

namespace glyphfall::game {

namespace {
// Shortest signed angular difference (a - b) wrapped to [-pi, pi].
float AngleDelta(float a, float b) {
  float d = a - b;
  d = std::remainder(d, glm::two_pi<float>());
  return d;
}

float LerpAngle(float from, float to, float t) {
  return from + AngleDelta(to, from) * t;
}
} // namespace

void PlayerController::reset(const glm::vec3& spawn) {
  m_pos = spawn;
  m_spawn = spawn;
  m_yaw = 0.0f;
  m_state = PlayerState::Idle;
  m_stateFrame = 0;
  m_combo = 0;
  m_comboQueued = -1;
  m_hitLanded = false;
  m_stamina = kStaminaMax;
  m_hp = kHpMax;
  m_regenTimer = 0.0f;
  m_rollDir = {0.0f, 0.0f, -1.0f};
  m_respawnTimer = 0;
  m_sprinting = false;
}

glm::vec3 PlayerController::attackOrigin(const glm::vec3& pos, float yaw) {
  const glm::vec3 fwd{std::sin(yaw), 0.0f, -std::cos(yaw)};
  return pos + fwd * 1.3f;
}

float PlayerController::attackDamage(int combo) {
  // Light 1, light 2, heavy finisher.
  static const float dmg[3] = {22.0f, 24.0f, 34.0f};
  return dmg[std::clamp(combo, 0, 2)];
}

float PlayerController::attackCost(int combo) {
  static const float cost[3] = {16.0f, 18.0f, 24.0f};
  return cost[std::clamp(combo, 0, 2)];
}

float PlayerController::attackKnockback(int combo) {
  static const float kb[3] = {1.6f, 1.8f, 4.5f};
  return kb[std::clamp(combo, 0, 2)];
}

bool PlayerController::iFramesActive() const {
  return m_state == PlayerState::Roll && m_stateFrame >= kRollIFrameStart &&
         m_stateFrame <= kRollIFrameEnd;
}

float PlayerController::rollSquash() const {
  if (m_state != PlayerState::Roll) return 0.0f;
  // Squash in, stretch back out: sine envelope over the roll.
  const float t = static_cast<float>(m_stateFrame) / static_cast<float>(kRollFrames);
  return std::sin(t * glm::pi<float>());
}

float PlayerController::attackProgress() const {
  if (m_state != PlayerState::Attack) return -1.0f;
  const float total = static_cast<float>(kAttackStartup + kAttackActive + kAttackRecovery);
  return std::clamp(static_cast<float>(m_stateFrame) / total, 0.0f, 1.0f);
}

void PlayerController::onParrySuccess() {
  m_parryTimer = 0;      // parry window spent
  m_riposteTimer = 90;   // 1.5 s to land the riposte
  GF_LOG_INFO("player", "PARRY! riposte window open (1.5s, x2 dmg)");
}

void PlayerController::takeDamage(float amount) {
  if (m_state == PlayerState::Dead) return;
  if (iFramesActive()) {
    GF_LOG_DEBUG("player", "i-frames: damage ignored");
    return;
  }
  m_hp = std::max(0.0f, m_hp - amount);
  GF_LOG_INFO("player", "took %.0f dmg (hp=%.0f)", amount, m_hp);
  if (m_hp <= 0.0f) {
    m_state = PlayerState::Dead;
    m_stateFrame = 0;
    m_respawnTimer = 120; // 2 seconds
    GF_LOG_WARN("player", "DIED — respawning in 2s");
  } else {
    m_state = PlayerState::Stagger;
    m_stateFrame = 0;
  }
}

HitEvent PlayerController::step(const InputFrame& in) {
  HitEvent hit;
  m_stateFrame++;
  if (m_parryTimer > 0) m_parryTimer--;
  if (m_riposteTimer > 0) m_riposteTimer--;

  // --- Stamina regen ------------------------------------------------------
  const bool acting = m_state == PlayerState::Roll || m_state == PlayerState::Attack;
  if (acting || m_sprinting) {
    m_regenTimer = kRegenDelay;
  } else if (m_regenTimer > 0.0f) {
    m_regenTimer = std::max(0.0f, m_regenTimer - kFixedDt);
  } else {
    m_stamina = std::min(kStaminaMax, m_stamina + kStaminaRegen * kFixedDt);
  }

  glm::vec3 mv = in.moveDir;
  mv.y = 0.0f;
  const float moveLen = std::min(1.0f, glm::length(mv));

  switch (m_state) {
    case PlayerState::Idle:
    case PlayerState::Run: {
      // --- Start roll ----------------------------------------------------
      if (in.dodgePressed && m_stamina >= kRollCost) {
        m_stamina -= kRollCost;
        m_state = PlayerState::Roll;
        m_stateFrame = 0;
        m_rollDir = moveLen > 0.1f ? glm::normalize(mv)
                                   : glm::vec3(std::sin(m_yaw), 0.0f, -std::cos(m_yaw));
        m_yaw = std::atan2(m_rollDir.x, -m_rollDir.z);
        GF_LOG_DEBUG("player", "roll (i-frames %d..%d)", kRollIFrameStart, kRollIFrameEnd);
        break;
      }
      // --- Parry ------------------------------------------------------------
      if (in.parryPressed && m_parryTimer == 0) {
        m_parryTimer = 10; // ~0.17 s active window
        GF_LOG_DEBUG("player", "parry raised");
      }
      // --- Start attack ----------------------------------------------------
      if (in.attackPressed && m_stamina >= attackCost(0)) {
        m_combo = 0;
        m_comboQueued = -1;
        m_hitLanded = false;
        m_stamina -= attackCost(0);
        m_state = PlayerState::Attack;
        m_stateFrame = 0;
        break;
      }
      // --- Locomotion -----------------------------------------------------
      m_sprinting = in.sprint && moveLen > 0.1f;
      if (m_sprinting) {
        m_stamina = std::max(0.0f, m_stamina - kSprintDrain * kFixedDt);
      }
      if (moveLen > 0.1f) {
        const float speed = m_sprinting && m_stamina > 1.0f ? kSprintSpeed : kWalkSpeed;
        m_pos += glm::normalize(mv) * speed * kFixedDt;
        const float targetYaw = std::atan2(mv.x, -mv.z);
        m_yaw = LerpAngle(m_yaw, targetYaw, std::min(1.0f, 14.0f * kFixedDt));
        m_state = PlayerState::Run;
      } else {
        m_state = PlayerState::Idle;
      }
      break;
    }

    case PlayerState::Roll: {
      m_pos += m_rollDir * kRollSpeed * kFixedDt;
      if (m_stateFrame >= kRollFrames) {
        m_state = PlayerState::Idle;
        m_stateFrame = 0;
      }
      break;
    }

    case PlayerState::Attack: {
      const bool inActive = m_stateFrame > kAttackStartup &&
                            m_stateFrame <= kAttackStartup + kAttackActive;
      // Small forward step during the active frames (lunge).
      if (inActive) {
        const glm::vec3 fwd{std::sin(m_yaw), 0.0f, -std::cos(m_yaw)};
        m_pos += fwd * 3.2f * kFixedDt;
      }
      // Resolve exactly one hit on the first active frame.
      if (inActive && !m_hitLanded) {
        m_hitLanded = true;
        hit.origin = attackOrigin(m_pos, m_yaw);
        hit.radius = 2.1f;
        hit.damage = attackDamage(m_combo);
        hit.knockback = attackKnockback(m_combo);
        hit.valid = true;
        if (m_riposteTimer > 0) {
          // Riposte: the parry counter-attack lands twice as hard.
          hit.damage *= 2.0f;
          hit.knockback *= 1.5f;
          m_riposteTimer = 0;
          GF_LOG_INFO("player", "RIPOSTE!");
        }
      }
      // Chain: a press inside the window queues the next combo hit.
      if (in.attackPressed && m_combo < 2 &&
          m_stateFrame > kAttackStartup &&
          m_stateFrame <= kAttackStartup + kAttackActive + kComboWindow) {
        m_comboQueued = m_combo + 1;
      }
      const int total = kAttackStartup + kAttackActive + kAttackRecovery;
      if (m_stateFrame >= total) {
        if (m_comboQueued >= 0 && m_stamina >= attackCost(m_comboQueued)) {
          m_combo = m_comboQueued;
          m_comboQueued = -1;
          m_hitLanded = false;
          m_stamina -= attackCost(m_combo);
          m_stateFrame = 0; // keep Attack state, next swing
        } else {
          m_combo = 0;
          m_state = PlayerState::Idle;
          m_stateFrame = 0;
        }
      }
      break;
    }

    case PlayerState::Stagger: {
      if (m_stateFrame >= 20) { // 1/3 s hitstun
        m_state = PlayerState::Idle;
        m_stateFrame = 0;
      }
      break;
    }

    case PlayerState::Dead: {
      if (--m_respawnTimer <= 0) {
        GF_LOG_INFO("player", "respawn at spawn");
        reset(m_spawn);
      }
      break;
    }
  }

  return hit;
}

} // namespace glyphfall::game
