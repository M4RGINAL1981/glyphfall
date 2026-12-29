// Input.cpp — SDL3 event pump, action edges, DS3-style input buffer.
#include "platform/Input.hpp"

#include "core/logging/Logger.hpp"

#include <cmath>

namespace glyphfall::platform {

Input::~Input() {
    // Input holds no SDL-owned resources; safe default destructor.
}

void Input::rebuildDefaults() {
    // Defaults: WASD move, Shift sprint, Space dodge, LMB/Ctrl attack,
    // RMB/Q lock-on, E interact, F parry, Esc pause.
    m_bindings = {};
    auto bind = [this](Action a, SDL_Scancode key, int mouse) {
        Binding b;
        b.key = key;
        b.mouseButton = mouse;
        m_bindings[static_cast<std::size_t>(a)] = b;
    };
    bind(Action::MoveUp,    SDL_SCANCODE_W, -1);
    bind(Action::MoveDown,  SDL_SCANCODE_S, -1);
    bind(Action::MoveLeft,  SDL_SCANCODE_A, -1);
    bind(Action::MoveRight, SDL_SCANCODE_D, -1);
    bind(Action::Sprint,    SDL_SCANCODE_LSHIFT, -1);
    bind(Action::Dodge,     SDL_SCANCODE_SPACE, -1);
    bind(Action::Attack,    SDL_SCANCODE_LCTRL, 0); // Ctrl or LMB
    bind(Action::Parry,     SDL_SCANCODE_F, -1);
    bind(Action::Interact,  SDL_SCANCODE_E, -1);
    bind(Action::LockOn,    SDL_SCANCODE_Q, SDL_BUTTON_RIGHT); // Q or RMB
    bind(Action::Pause,     SDL_SCANCODE_ESCAPE, -1);
    bind(Action::Cast,      SDL_SCANCODE_G, -1);

    // Ctrl is a second binding for Attack — handle via OR in isActionDown.
    // Store it as a secondary scancode in the buffer map by re-binding?
    // Simpler: keep primary table; Ctrl handled here explicitly.
    m_bindings[static_cast<std::size_t>(Action::Attack)].key = SDL_SCANCODE_LCTRL;

    m_heldNow.fill(false);
    m_heldPrev.fill(false);
    for (auto& bp : m_buffer) {
        bp.frame = 0;
        bp.consumed = true;
    }
    m_sample = {};
    GF_LOG_INFO("Input", "Default bindings rebuilt (WASD/Shift/Space/LMB-Ctrl/RMB-Q/E/F)");
}

void Input::setBinding(Action a, Binding b) {
    auto idx = static_cast<std::size_t>(a);
    if (idx < kActionCount) {
        m_bindings[idx] = b;
    }
}

void Input::applyEvent(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: {
        const auto sc = e.key.scancode;
        for (std::size_t i = 0; i < kActionCount; ++i) {
            if (m_bindings[i].key != SDL_SCANCODE_UNKNOWN &&
                m_bindings[i].key == sc) {
                if (!m_heldNow[i]) {
                    m_heldNow[i] = true;
                    m_buffer[i].frame = m_frame;
                    m_buffer[i].consumed = false;
                }
            }
        }
        break;
    }
    case SDL_EVENT_KEY_UP: {
        const auto sc = e.key.scancode;
        for (std::size_t i = 0; i < kActionCount; ++i) {
            if (m_bindings[i].key != SDL_SCANCODE_UNKNOWN &&
                m_bindings[i].key == sc) {
                m_heldNow[i] = false;
            }
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        const int btn = e.button.button;
        for (std::size_t i = 0; i < kActionCount; ++i) {
            if (m_bindings[i].mouseButton == btn) {
                if (!m_heldNow[i]) {
                    m_heldNow[i] = true;
                    m_buffer[i].frame = m_frame;
                    m_buffer[i].consumed = false;
                }
            }
        }
        // LMB doubles as Attack even if bound elsewhere; ensure Attack latches.
        if (btn == SDL_BUTTON_LEFT) {
            const auto atk = static_cast<std::size_t>(Action::Attack);
            if (m_bindings[atk].mouseButton != SDL_BUTTON_LEFT) {
                // Ctrl is bound; LMB is the alias mouse button for Attack.
                m_heldNow[atk] = true;
                m_buffer[atk].frame = m_frame;
                m_buffer[atk].consumed = false;
            }
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const int btn = e.button.button;
        for (std::size_t i = 0; i < kActionCount; ++i) {
            if (m_bindings[i].mouseButton == btn) {
                m_heldNow[i] = false;
            }
        }
        if (btn == SDL_BUTTON_LEFT) {
            const auto atk = static_cast<std::size_t>(Action::Attack);
            if (m_bindings[atk].mouseButton != SDL_BUTTON_LEFT) {
                m_heldNow[atk] = false;
            }
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        m_sample.mouseDX += e.motion.xrel;
        m_sample.mouseDY += e.motion.yrel;
        m_sample.mouseLatched = true;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        // Positive = scroll away from user (zoom out), matches camera convention.
        m_sample.wheel += e.wheel.y;
        break;
    default:
        break;
    }
}

void Input::beginFrame(SDL_Event* events, std::size_t eventCount) {
    m_sample.mouseDX = 0.f;
    m_sample.mouseDY = 0.f;
    m_sample.wheel = 0.f;
    m_sample.mouseLatched = false;
    for (std::size_t i = 0; i < eventCount; ++i) {
        applyEvent(events[i]);
    }
    m_heldPrev = m_heldNow;
    ++m_frame;
}

bool Input::pressed(Action a) const {
    const auto i = static_cast<std::size_t>(a);
    return i < kActionCount && m_heldNow[i] && !m_heldPrev[i];
}

bool Input::released(Action a) const {
    const auto i = static_cast<std::size_t>(a);
    return i < kActionCount && !m_heldNow[i] && m_heldPrev[i];
}

bool Input::held(Action a) const {
    const auto i = static_cast<std::size_t>(a);
    return i < kActionCount && m_heldNow[i];
}

bool Input::consumeBufferedPress(Action a, std::uint32_t bufferFrames,
                                 std::uint32_t currentFrame) {
    const auto i = static_cast<std::size_t>(a);
    if (i >= kActionCount) return false;
    auto& bp = m_buffer[i];
    if (bp.consumed) return false;
    if (currentFrame > bp.frame && currentFrame - bp.frame <= bufferFrames) {
        bp.consumed = true;
        return true;
    }
    if (currentFrame - bp.frame > bufferFrames) {
        bp.consumed = true; // expired
    }
    return false;
}

glm::vec2 Input::movement() const {
    glm::vec2 v{0.f, 0.f};
    if (held(Action::MoveUp)) v.y += 1.f;
    if (held(Action::MoveDown)) v.y -= 1.f;
    if (held(Action::MoveLeft)) v.x -= 1.f;
    if (held(Action::MoveRight)) v.x += 1.f;
    const float len = glm::length(v);
    if (len > 1.f) v /= len;
    return v;
}

} // namespace glyphfall::platform
