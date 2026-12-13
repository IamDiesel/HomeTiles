#pragma once

// The board's microphone: an I2S MEMS microphone without a codec on its own
// I2S port (Waveshare ESP32-S3-Touch-LCD-1.85 demo, MIC_Speech: BCLK 15,
// WS 2, DIN 39, 32-bit Philips slots, samples >> 14). The speaker keeps its
// own port, so both can run at once.
//
// Test recording (user 2026-12-13, BabyCam push-to-talk stage 1): a few
// seconds into PSRAM, fetched as a WAV file from the Web Admin
// (/api/debug/mic-test, /api/debug/mic-test.wav).

#include <stddef.h>
#include <stdint.h>

namespace mic_capture {

constexpr uint32_t kMaxSeconds = 10;
constexpr size_t kWavHeaderBytes = 44;

// Starts a recording in its own task. False while one runs or without memory.
bool start(uint32_t rate_hz, uint32_t seconds);
bool busy();
// The finished recording (mono, 16 bit). False while recording or before the
// first one. The samples stay valid until the next start().
bool get(const int16_t** samples, size_t* count, uint32_t* rate_hz);
// One line of JSON about the last recording: rate, samples, peak of each
// slot in percent of full scale, the slot kept, DC offset.
void describe(char* out, size_t out_size);
void wavHeader(uint8_t out[kWavHeaderBytes], uint32_t data_bytes, uint32_t rate_hz);

}  // namespace mic_capture
