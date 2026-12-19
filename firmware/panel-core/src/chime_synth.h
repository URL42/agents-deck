#pragma once
// What the board's sounds (chime.h) sound like: a few soft mallet notes each,
// made from sines here, so no audio file ships.
//
//   Ask    two notes going up (E5, A5): "hey?"
//   Done   two notes coming down, softer (A5, E5): "finished"
//   Error  the same low note twice (E4)
//
// A note is a sine with two faint overtones, a 4 ms attack and an exponential
// fade. A small speaker barely plays below ~300 Hz, so the low one leans on
// its overtones. chimeRender() scales a sound so its loudest sample is `gain`
// of full scale, and the last 10 ms fade to silence (no click at the end).
//
// No display, no Arduino, no heap: host-tested in tests/test_chime.cpp.
#include <math.h>
#include <stdint.h>

#include "chime.h"

struct ChimeNote {
  float hz, at, amp, tau;   // pitch, start (s), loudness, fade time constant (s)
  float over2, over3;       // the 2nd and 3rd harmonics' loudness
};

struct ChimeSound {
  const ChimeNote* notes;
  int count;
  float length;             // seconds
};

static inline ChimeSound chimeSound(Chime k) {
  static const ChimeNote ask[] = {{659.25f, 0.00f, 1.0f, 0.16f, 0.25f, 0.08f},
                                  {880.00f, 0.13f, 1.0f, 0.22f, 0.25f, 0.08f}};
  static const ChimeNote done[] = {{880.00f, 0.00f, 0.8f, 0.14f, 0.20f, 0.05f},
                                   {659.25f, 0.12f, 0.8f, 0.24f, 0.20f, 0.05f}};
  static const ChimeNote error[] = {{329.63f, 0.00f, 1.0f, 0.10f, 0.55f, 0.30f},
                                    {329.63f, 0.20f, 1.0f, 0.14f, 0.55f, 0.30f}};
  switch (k) {
    case Chime::Ask:   return {ask, 2, 0.85f};
    case Chime::Done:  return {done, 2, 0.85f};
    case Chime::Error: return {error, 2, 0.75f};
    default:           return {nullptr, 0, 0.f};
  }
}

static inline uint32_t chimeFrames(Chime k, uint32_t rate) { return (uint32_t)(chimeSound(k).length * (float)rate); }

// Frame `n` of the sound at `rate`, before scaling.
static inline float chimeValue(const ChimeSound& s, uint32_t n, uint32_t rate) {
  constexpr float kTwoPi = 6.28318531f, kAttack = 0.004f;
  const float t = (float)n / (float)rate;
  float v = 0;
  for (int i = 0; i < s.count; i++) {
    const ChimeNote& o = s.notes[i];
    const float u = t - o.at;
    if (u < 0) continue;
    const float env = o.amp * (u < kAttack ? u / kAttack : 1.f) * expf(-u / o.tau);
    const float p = kTwoPi * o.hz * u;
    v += env * (sinf(p) + o.over2 * sinf(2 * p) + o.over3 * sinf(3 * p));
  }
  return v;
}

// Renders sound `k` into `out` (at most `cap` frames, mono 16-bit), its peak
// at `gain` (0..1) of full scale. Returns the frames written.
static inline uint32_t chimeRender(Chime k, uint32_t rate, int16_t* out, uint32_t cap, float gain) {
  const ChimeSound s = chimeSound(k);
  uint32_t frames = chimeFrames(k, rate);
  if (frames > cap) frames = cap;
  if (!s.count || !frames) return 0;
  float peak = 0;
  for (uint32_t n = 0; n < frames; n++) {
    const float v = fabsf(chimeValue(s, n, rate));
    if (v > peak) peak = v;
  }
  if (peak <= 0) return 0;
  const float scale = gain * 32767.f / peak;
  const uint32_t fade = rate / 100;   // 10 ms
  for (uint32_t n = 0; n < frames; n++) {
    float v = chimeValue(s, n, rate) * scale;
    if (n + fade >= frames) v *= (float)(frames - 1 - n) / (float)fade;
    out[n] = (int16_t)lroundf(v);
  }
  return frames;
}
