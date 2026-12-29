// Input.hpp — action mapping over SDL3 keyboard/mouse with edge triggers
// and a DS3-style input buffer.
#pragma once

#include <SDL3/SDL.h>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace glyphfall::platform {

enum class Action : int {
    MoveUp = 0,
    MoveDown,
    MoveLeft,
    MoveRight,
    Sprint,
    Dodge,
    Attack,
    Parry,
    Interact,
    LockOn,
    Pause,
    Cast,   // arcane bolt projectile (G)
    ActionCount
};

inline constexpr std::size_t kActionCount = static_cast<std::size_t>(Action::ActionCount);

// Raw per-frame binding state.
struct Binding {
    SDL_Scancode key = SDL_Scancode::SDL_SCANCODE_UNKNOWN;
    int mouseButton = -1; // 0 left, 1 middle, 2 right; -1 = none
};

struct InputSample {
    // Continuous analog-ish movement for this frame (-1..1).
    float moveX = 0.f;
    float moveY = 0.f;
    // Accumulated scroll wheel this frame (+ = scroll away from user).
    float wheel = 0.f;
    // Mouse delta this frame (camera).
    float mouseDX = 0.f;
    float mouseDY = 0.f;
    bool mouseLatched = false;
};

// Input buffer entry: remembers when a press happened so combat FSMs can
// consume it within a small window (DS3-style buffering).
struct BufferedPress {
    Uint32 frame = 0;
    bool consumed = false;
};

class Input {
public:
    Input() = default;
    ~Input();
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    Input(Input&&) = delete;
    Input& operator=(Input&&) = delete;

    // Rebuilds the default WASD/Shift/Space/LMB/Ctrl/E/RMB-Q layout.
    void rebuildDefaults();
    void setBinding(Action a, Binding b);

    // Call once per rendered frame BEFORE consuming; pumps SDL events.
    void beginFrame(SDL_Event* events, std::size_t eventCount);

    // Edge trigger: true only on the frame the action was pressed.
    bool pressed(Action a) const;
    bool released(Action a) const;
    bool held(Action a) const;

    // Buffered press for combat FSMs: returns true and marks consumed if a
    // press occurred within `bufferFrames` frames and the FSM can use it.
    bool consumeBufferedPress(Action a, std::uint32_t bufferFrames, std::uint32_t currentFrame);

    InputSample sample() const { return m_sample; }

    // Movement axes with optional 8-way clamping to unit length.
    glm::vec2 movement() const;

    std::uint32_t frame() const { return m_frame; }

private:
    void applyEvent(const SDL_Event& e);

    std::array<Binding, kActionCount> m_bindings{};
    std::array<bool, kActionCount> m_heldNow{};
    std::array<bool, kActionCount> m_heldPrev{};
    std::array<BufferedPress, kActionCount> m_buffer{};
    InputSample m_sample{};
    std::uint32_t m_frame = 0;
};

} // namespace glyphfall::platform
