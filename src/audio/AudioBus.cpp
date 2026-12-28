// AudioBus.cpp — miniaudio playback + fully procedural sound banks.
//
// Every Sound is synthesised once at init into a mono float PCM buffer at
// the device sample rate (filtered noise bursts, decaying inharmonic
// partials, low thumps). A single data callback mixes up to 3 concurrent
// voices per sound with per-voice pitch/jitter, so repeats never sound
// mechanical. RuneAmbient is a seamless 2 s loop (all frequencies are
// integer multiples of 0.5 Hz over the loop length).
#include "audio/AudioBus.hpp"

#include <core/logging/Logger.hpp>

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

namespace glyphfall::audio {

namespace {

constexpr const char* kTag = "Audio";
constexpr int kVoices = 3;

// --- synthesis helpers -------------------------------------------------------
float noise(std::mt19937& rng) {
  std::uniform_real_distribution<float> d(-1.0f, 1.0f);
  return d(rng);
}

// One-pole lowpass state.
struct LowPass {
  float y = 0.0f;
  float coeff(float cutoffHz, float rate) {
    // Simple RC approximation, clamped for stability.
    float rc = 1.0f / (6.2831853f * cutoffHz);
    float dt = 1.0f / rate;
    float a = dt / (rc + dt);
    return a < 1.0f ? a : 1.0f;
  }
  float run(float x, float a) {
    y += a * (x - y);
    return y;
  }
};

std::vector<float> synthFootstep(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.16f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    float thud = std::sin(6.2831853f * 72.0f * t) * std::exp(-t * 34.0f);
    float n = lp.run(noise(rng), lp.coeff(900.0f, static_cast<float>(rate)));
    out[i] = thud * 0.8f + n * 0.35f * std::exp(-t * 50.0f);
  }
  return out;
}

std::vector<float> synthRoll(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.42f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    const float u = t / dur;
    // Cutoff sweeps 900 -> 250 Hz while the cloth-noise envelope swells.
    float cutoff = 900.0f - 650.0f * u;
    float env = std::sin(3.14159265f * u) * std::exp(-u * 2.0f);
    out[i] = lp.run(noise(rng), lp.coeff(cutoff, static_cast<float>(rate))) * env * 1.6f;
  }
  return out;
}

std::vector<float> synthSwing(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.24f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    const float u = t / dur;
    float cutoff = 400.0f + 900.0f * std::sin(3.14159265f * u);
    float env = std::sin(3.14159265f * u);
    out[i] = lp.run(noise(rng), lp.coeff(cutoff, static_cast<float>(rate))) * env * 0.9f;
  }
  return out;
}

std::vector<float> synthHitFlesh(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.20f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    float thump = std::sin(6.2831853f * 130.0f * t) * std::exp(-t * 26.0f);
    float n = lp.run(noise(rng), lp.coeff(1400.0f, static_cast<float>(rate)));
    out[i] = thump * 0.9f + n * 0.5f * std::exp(-t * 40.0f);
  }
  return out;
}

std::vector<float> synthParry(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.55f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  // Inharmonic metal partials with fast exponential decay + a noise click.
  const float partials[4] = {1240.0f, 1867.0f, 2489.0f, 3110.0f};
  const float decay[4] = {7.0f, 9.0f, 11.0f, 13.0f};
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    float s = 0.0f;
    for (int p = 0; p < 4; ++p) {
      s += std::sin(6.2831853f * partials[p] * t * (1.0f + 0.002f * p))
           * std::exp(-t * decay[p]) * (0.30f / (p + 1));
    }
    float click = lp.run(noise(rng), lp.coeff(4000.0f, static_cast<float>(rate)))
                  * std::exp(-t * 70.0f) * 0.6f;
    out[i] = s + click;
  }
  return out;
}

std::vector<float> synthHurt(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.32f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    const float u = t / dur;
    // Pitch drops 190 -> 120 Hz (grunted groan), plus a breathy noise tail.
    float f = 190.0f - 70.0f * u;
    float groan = std::sin(6.2831853f * f * t) * std::exp(-t * 11.0f);
    groan += 0.4f * std::sin(6.2831853f * f * 2.0f * t) * std::exp(-t * 14.0f);
    float n = lp.run(noise(rng), lp.coeff(700.0f, static_cast<float>(rate)));
    out[i] = groan * 0.8f + n * 0.25f * std::exp(-t * 18.0f);
  }
  return out;
}

std::vector<float> synthDeath(uint32_t rate, std::mt19937& rng) {
  const float dur = 0.80f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    float thud = std::sin(6.2831853f * 58.0f * t) * std::exp(-t * 7.0f);
    // Wooden clack partials as the mannequin hits the floor.
    float clack = std::sin(6.2831853f * 310.0f * t) * std::exp(-t * 22.0f) * 0.4f
                + std::sin(6.2831853f * 520.0f * t) * std::exp(-t * 26.0f) * 0.25f;
    float n = lp.run(noise(rng), lp.coeff(500.0f, static_cast<float>(rate)));
    out[i] = thud * 0.9f + clack + n * 0.4f * std::exp(-t * 12.0f);
  }
  return out;
}

std::vector<float> synthPlayerDeath(uint32_t rate, std::mt19937& rng) {
  const float dur = 1.20f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  LowPass lp;
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    const float u = t / dur;
    // Long descending groan (140 -> 55 Hz) + a floor thud at the end.
    float f = 140.0f - 85.0f * u;
    float groan = std::sin(6.2831853f * f * t) * (0.5f + 0.5f * (1.0f - u));
    groan += 0.35f * std::sin(6.2831853f * f * 1.5f * t);
    float thud = std::sin(6.2831853f * 48.0f * t) * std::exp(-std::max(0.0f, t - 0.75f) * 9.0f)
                 * (t > 0.75f ? 1.0f : 0.0f);
    float n = lp.run(noise(rng), lp.coeff(600.0f, static_cast<float>(rate)));
    out[i] = groan * 0.55f * std::exp(-t * 2.2f) + thud * 0.9f + n * 0.2f * (1.0f - u);
  }
  return out;
}

std::vector<float> synthRuneLoop(uint32_t rate, std::mt19937& rng) {
  // Exactly 2 s, seamless: every frequency is an integer multiple of 0.5 Hz.
  const float dur = 2.0f;
  std::vector<float> out(static_cast<size_t>(dur * rate));
  for (size_t i = 0; i < out.size(); ++i) {
    const float t = static_cast<float>(i) / rate;
    float lfo = 0.6f + 0.4f * std::sin(6.2831853f * 0.5f * t);
    float s = std::sin(6.2831853f * 110.0f * t)
            + 0.6f * std::sin(6.2831853f * 110.55f * t)
            + 0.5f * std::sin(6.2831853f * 165.0f * t);
    // Tiny shimmer noise, lowpassed and gently modulated.
    float n = noise(rng) * 0.05f * lfo;
    out[i] = (s * 0.22f + n) * lfo;
  }
  (void)rng;
  return out;
}

} // namespace

struct AudioBus::Impl {
  ma_device device{};
  uint32_t rate = 48000;
  std::vector<std::vector<float>> pcm; // one bank per Sound
  // Active one-shot voices: offset in frames into the bank, pitch, gain.
  struct Voice { float offset = 0.0f; float pitch = 1.0f; float gain = 0.0f; };
  std::vector<std::array<Voice, kVoices>> voices;
  int rr[static_cast<int>(Sound::Count)] = {};
  std::mt19937 rng{std::random_device{}()};
  float ambientPhase = 0.0f; // looping rune pad position (frames)
  bool ambientOn = false;
  float masterVolume = 1.0f;

  void mix(float* out, uint32_t frameCount) {
    const int channels = device.playback.channels;
    std::memset(out, 0, sizeof(float) * frameCount * channels);
    const float master = masterVolume; // member of Impl::mix
    for (int s = 0; s < static_cast<int>(Sound::Count); ++s) {
      if (s == static_cast<int>(Sound::RuneAmbient)) continue; // mixed below
      const auto& bank = pcm[s];
      if (bank.empty()) continue;
      for (auto& v : voices[s]) {
        if (v.gain <= 0.0f) continue;
        for (uint32_t f = 0; f < frameCount; ++f) {
          const float idx = v.offset;
          const size_t i0 = static_cast<size_t>(idx);
          if (i0 + 1 >= bank.size()) { v.gain = 0.0f; break; }
          const float frac = idx - static_cast<float>(i0);
          const float sample = (bank[i0] * (1.0f - frac) + bank[i0 + 1] * frac) * v.gain * master;
          for (int c = 0; c < channels; ++c) out[f * channels + c] += sample;
          v.offset += v.pitch;
        }
      }
    }
    // Rune ambient: continuous loop, quiet bed under the arena.
    if (ambientOn && !pcm[static_cast<int>(Sound::RuneAmbient)].empty()) {
      const auto& bank = pcm[static_cast<int>(Sound::RuneAmbient)];
      const float g = 0.35f * master;
      for (uint32_t f = 0; f < frameCount; ++f) {
        const size_t i0 = static_cast<size_t>(ambientPhase) % bank.size();
        const float sample = bank[i0] * g;
        for (int c = 0; c < channels; ++c) out[f * channels + c] += sample;
        ambientPhase += 1.0f;
      }
    }
  }

  float master() const { return masterVolume; }
};

// The callback needs access to the bus; miniaudio hands pUserData back.
static void dataCallback(ma_device* pDevice, void* pOutput, const void*, ma_uint32 frameCount) {
  auto* bus = static_cast<AudioBus*>(pDevice->pUserData);
  if (!bus) return;
  bus->mixFrames(static_cast<float*>(pOutput), frameCount);
}

bool AudioBus::initialize() {
  if (m_ready) return true;
  m_impl = new Impl();
  m_impl->pcm.resize(static_cast<int>(Sound::Count));
  m_impl->voices.resize(static_cast<int>(Sound::Count));

  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.format = ma_format_f32;
  cfg.playback.channels = 2;
  cfg.sampleRate = 0; // device default
  cfg.periodSizeInFrames = 512;
  cfg.dataCallback = dataCallback;

  ma_result res = ma_device_init(nullptr, &cfg, &m_impl->device);
  if (res != MA_SUCCESS) {
    GF_LOG_WARN(kTag, "no audio playback device (res=%d) — running silent", (int)res);
    delete m_impl;
    m_impl = nullptr;
    return false;
  }
  m_impl->device.pUserData = this;
  m_impl->rate = m_impl->device.sampleRate;

  auto& rng = m_impl->rng;
  m_impl->pcm[static_cast<int>(Sound::Footstep)]    = synthFootstep(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::Roll)]        = synthRoll(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::AttackSwing)] = synthSwing(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::HitFlesh)]    = synthHitFlesh(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::HitParry)]    = synthParry(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::PlayerHurt)]  = synthHurt(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::DummyDeath)]  = synthDeath(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::PlayerDeath)] = synthPlayerDeath(m_impl->rate, rng);
  m_impl->pcm[static_cast<int>(Sound::RuneAmbient)] = synthRuneLoop(m_impl->rate, rng);
  m_impl->ambientOn = true;

  if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
    GF_LOG_WARN(kTag, "ma_device_start failed — running silent");
    ma_device_uninit(&m_impl->device);
    delete m_impl;
    m_impl = nullptr;
    return false;
  }
  m_ready = true;
  GF_LOG_INFO(kTag, "AudioBus ready: %u Hz, %d procedural banks", m_impl->rate,
              static_cast<int>(Sound::Count));
  return true;
}

void AudioBus::shutdown() {
  if (!m_ready) return;
  ma_device_uninit(&m_impl->device);
  delete m_impl;
  m_impl = nullptr;
  m_ready = false;
}

void AudioBus::play(Sound s, float volume) {
  if (!m_ready || !m_impl) return;
  const int idx = static_cast<int>(s);
  if (idx < 0 || idx >= static_cast<int>(Sound::Count)) return;
  auto& bank = m_impl->pcm[idx];
  if (bank.empty()) return;
  int& rr = m_impl->rr[idx];
  auto& voice = m_impl->voices[idx][rr % kVoices];
  ++rr;
  std::uniform_real_distribution<float> jit(0.9f, 1.1f);
  std::uniform_real_distribution<float> vol(0.85f, 1.0f);
  voice.offset = 0.0f;
  voice.pitch = jit(m_impl->rng);
  voice.gain = volume * vol(m_impl->rng);
}

void AudioBus::mixFrames(float* out, uint32_t frameCount) {
  if (m_ready && m_impl) m_impl->mix(out, frameCount);
}

void AudioBus::setAmbientOn(bool on) {
  if (m_impl) m_impl->ambientOn = on;
}

void AudioBus::setMasterVolume(float v) {
  const float clamped = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
  m_masterVolume = clamped;
  if (m_impl) m_impl->masterVolume = clamped;
}

} // namespace glyphfall::audio
