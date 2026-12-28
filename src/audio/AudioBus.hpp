// AudioBus.hpp — miniaudio playback bus with fully procedural sound banks.
//
// No audio assets: every sound is synthesised at init time into PCM buffers
// (filtered noise bursts, decaying inharmonic partials for metal clangs,
// low thumps), so the game stays asset-free and loads instantly. One shared
// ma_device + a handful of ma_sound sources; play() picks a free voice with
// slight random pitch/volume jitter so repeats never sound mechanical.
#pragma once

#include <cstdint>
#include <string>

namespace glyphfall::audio {

enum class Sound : int {
  Footstep = 0,
  Roll,
  AttackSwing,
  HitFlesh,
  HitParry,
  PlayerHurt,
  DummyDeath,
  PlayerDeath,
  RuneAmbient, // looping low arcane pad
  Count
};

// Convenience alias used by the game layer.
using SoundId = Sound;

inline const char* toString(Sound s) {
  switch (s) {
    case Sound::Footstep: return "Footstep";
    case Sound::Roll: return "Roll";
    case Sound::AttackSwing: return "AttackSwing";
    case Sound::HitFlesh: return "HitFlesh";
    case Sound::HitParry: return "HitParry";
    case Sound::PlayerHurt: return "PlayerHurt";
    case Sound::DummyDeath: return "DummyDeath";
    case Sound::PlayerDeath: return "PlayerDeath";
    case Sound::RuneAmbient: return "RuneAmbient";
  }
  return "?";
}

class AudioBus {
public:
  AudioBus() = default;
  ~AudioBus() { shutdown(); }
  AudioBus(const AudioBus&) = delete;
  AudioBus& operator=(const AudioBus&) = delete;

  // Creates the playback device and synthesises every bank. Safe to call
  // when no audio device exists (returns false, game runs silent).
  bool initialize();
  void shutdown();

  // Internal: mixes up to 3 concurrent voices per sound into `out`.
  // Called from the miniaudio data callback; not part of the game API.
  void mixFrames(float* out, uint32_t frameCount);

  // Fire-and-forget one-shot; `volume` 0..1, pitch jitter +-10%.
  void play(Sound s, float volume = 1.0f);
  // Master volume 0..1; 0 mutes everything (used by the F4 HUD toggle).
  void setMasterVolume(float v);
  // Toggle the looping rune ambience bed (starts on by default in initialize).
  void setAmbientOn(bool on);
  float masterVolume() const { return m_masterVolume; }
  bool ready() const { return m_ready; }

private:
  struct Impl;
  Impl* m_impl = nullptr;
  bool m_ready = false;
  float m_masterVolume = 0.8f;
};

} // namespace glyphfall::audio
