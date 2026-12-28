// AudioSystem.hpp — procedural SFX bus (miniaudio, no asset files).
//
// Every sound is synthesised at init into a PCM buffer (noise bursts, sine
// thumps, metallic pings) so the game ships zero audio assets and stays in
// the "low-poly, procedural" spirit. Playback is one ma_sound per id with a
// hard retrigger (stop + start), which is enough for a vertical slice.
#pragma once

#include <glm/glm.hpp>

namespace glyphfall::audio {

enum class SoundId : int {
  Footstep = 0,
  Swing,     // attack whoosh
  Hit,       // melee connect (thud + crunch)
  Parry,     // clang + shimmer
  Roll,      // dodge whoosh
  Death,     // low boom
  Count
};

class AudioSystem {
public:
  AudioSystem() = default;
  ~AudioSystem() { shutdown(); }
  AudioSystem(const AudioSystem&) = delete;
  AudioSystem& operator=(const AudioSystem&) = delete;

  // Opens the default playback device and synthesises all buffers. Returns
  // false and leaves the system silent (play() becomes a no-op) on failure —
  // audio must never take the game down.
  bool initialize();
  void shutdown();

  void play(SoundId id, float volume = 1.0f);
  void setMasterVolume(float v);
  [[nodiscard]] bool initialized() const { return m_ok; }

private:
  bool synthesizeAll();
  void freeAll();

  void* m_device = nullptr;   // ma_device* (opaque to keep miniaudio out of the header)
  void* m_sounds[static_cast<int>(SoundId::Count)] = {}; // ma_sound*
  bool m_ok = false;
  float m_master = 0.8f;
  // Generated PCM lives here for the lifetime of the system; the ma_buffer
  // data sources point into it.
  struct Impl;
  Impl* m_impl = nullptr;
};

} // namespace glyphfall::audio
