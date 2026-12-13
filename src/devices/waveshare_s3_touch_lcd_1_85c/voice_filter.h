#pragma once

// The optional voice filter of push-to-talk (user 2026-12-13: the voice should
// arrive without noise): the band of speech (a high-pass against rumble and
// handling noise, a low-pass against hiss) and a downward expander that
// follows the room's noise floor and turns the pauses down. One sample at a
// time, no memory beyond its state.

#include <cmath>
#include <cstdint>

class VoiceFilter {
 public:
  explicit VoiceFilter(float rate_hz) {
    high_.set(rate_hz, 130.0f, true);
    low_.set(rate_hz, 5200.0f, false);
    attack_ = coefficient(rate_hz, 0.002f);
    release_ = coefficient(rate_hz, 0.080f);
    open_ = coefficient(rate_hz, 0.004f);
    close_ = coefficient(rate_hz, 0.180f);
    // The floor estimate doubles in about 6 s under steady sound.
    rise_ = std::pow(2.0f, 1.0f / (rate_hz * 6.0f));
  }

  float process(float sample) {
    const float x = low_.run(high_.run(sample));
    const float magnitude = std::fabs(x);
    envelope_ += (magnitude - envelope_) * (magnitude > envelope_ ? attack_ : release_);
    // The noise floor: the quietest the envelope gets, creeping up slowly.
    floor_ = envelope_ < floor_ ? envelope_ : floor_ * rise_;
    if (floor_ < kFloorMin) floor_ = kFloorMin;
    const float threshold = floor_ * kOpenRatio;
    float target = 1.0f;
    if (envelope_ < threshold) {
      const float ratio = envelope_ / threshold;
      target = ratio * ratio;
      if (target < kClosed) target = kClosed;
    }
    gain_ += (target - gain_) * (target > gain_ ? open_ : close_);
    return x * gain_;
  }

 private:
  // RBJ second-order Butterworth section.
  struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void set(float rate_hz, float corner_hz, bool high_pass) {
      const float w = 2.0f * 3.14159265f * corner_hz / rate_hz;
      const float c = std::cos(w);
      const float alpha = std::sin(w) / (2.0f * 0.70710678f);
      const float a0 = 1.0f + alpha;
      if (high_pass) {
        b0 = (1.0f + c) / 2.0f / a0;
        b1 = -(1.0f + c) / a0;
      } else {
        b0 = (1.0f - c) / 2.0f / a0;
        b1 = (1.0f - c) / a0;
      }
      b2 = b0;
      a1 = -2.0f * c / a0;
      a2 = (1.0f - alpha) / a0;
    }
    float run(float x) {
      const float y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;
      return y;
    }
  };

  static float coefficient(float rate_hz, float seconds) { return 1.0f - std::exp(-1.0f / (rate_hz * seconds)); }

  // In 16-bit sample units before the gain.
  static constexpr float kFloorMin = 12.0f;
  // Speech opens the expander this far above the floor; closed is -26 dB.
  static constexpr float kOpenRatio = 4.0f;
  static constexpr float kClosed = 0.05f;

  Biquad high_, low_;
  float attack_, release_, open_, close_, rise_;
  float envelope_ = 0.0f;
  float floor_ = 400.0f;
  float gain_ = 0.0f;
};
