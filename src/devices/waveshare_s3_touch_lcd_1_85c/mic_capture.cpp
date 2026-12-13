#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/mic_capture.h"

#include <Arduino.h>
#include <driver/i2s_std.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>

namespace mic_capture {
namespace {

constexpr gpio_num_t kBclk = GPIO_NUM_15;
constexpr gpio_num_t kWs = GPIO_NUM_2;
constexpr gpio_num_t kDin = GPIO_NUM_39;
// The microphone's 24 significant bits sit at the top of the 32-bit slot;
// the demo keeps bits 29..14, a 4x gain over the plain top 16.
constexpr int kShift = 14;
constexpr size_t kChunkFrames = 256;
constexpr uint32_t kSettleMs = 150;

volatile bool g_busy = false;
bool g_have = false;
int16_t* g_samples = nullptr;
size_t g_capacity = 0;
size_t g_count = 0;
uint32_t g_rate = 0;
uint32_t g_want_frames = 0;
int32_t g_peak_left = 0;
int32_t g_peak_right = 0;
int32_t g_dc = 0;
bool g_kept_right = false;
uint32_t g_clipped = 0;
esp_err_t g_error = ESP_OK;

inline int16_t toPcm(int32_t raw) {
  const int32_t value = raw >> kShift;
  if (value > 32767) return 32767;
  if (value < -32768) return -32768;
  return static_cast<int16_t>(value);
}

void task(void*) {
  i2s_chan_handle_t rx = nullptr;
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  esp_err_t err = i2s_new_channel(&chan, nullptr, &rx);
  if (err == ESP_OK) {
    i2s_std_config_t config = {};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(g_rate);
    // Both slots are read: the test keeps the louder one and reports both.
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = kBclk;
    config.gpio_cfg.ws = kWs;
    config.gpio_cfg.dout = I2S_GPIO_UNUSED;
    config.gpio_cfg.din = kDin;
    err = i2s_channel_init_std_mode(rx, &config);
    if (err == ESP_OK) err = i2s_channel_enable(rx);
  }

  static int32_t raw[kChunkFrames * 2];
  // Left and right go into the two halves of the buffer; the louder half
  // is moved to the front afterwards.
  int16_t* left = g_samples;
  int16_t* right = g_samples + g_want_frames;
  size_t frames = 0;
  int64_t sum_left = 0;
  int64_t sum_right = 0;
  if (err == ESP_OK) {
    const uint32_t settle_until = millis() + kSettleMs;
    while (err == ESP_OK && frames < g_want_frames) {
      size_t got = 0;
      err = i2s_channel_read(rx, raw, sizeof(raw), &got, pdMS_TO_TICKS(1000));
      if (err != ESP_OK) break;
      if (static_cast<int32_t>(millis() - settle_until) < 0) continue;
      const size_t chunk = got / (2 * sizeof(int32_t));
      for (size_t i = 0; i < chunk && frames < g_want_frames; ++i, ++frames) {
        left[frames] = toPcm(raw[2 * i]);
        right[frames] = toPcm(raw[2 * i + 1]);
        sum_left += left[frames];
        sum_right += right[frames];
      }
    }
  }
  if (rx) {
    i2s_channel_disable(rx);
    i2s_del_channel(rx);
  }

  // Peaks around each slot's own DC offset.
  const int32_t dc_left = frames ? static_cast<int32_t>(sum_left / static_cast<int64_t>(frames)) : 0;
  const int32_t dc_right = frames ? static_cast<int32_t>(sum_right / static_cast<int64_t>(frames)) : 0;
  int32_t peak_left = 0;
  int32_t peak_right = 0;
  for (size_t i = 0; i < frames; ++i) {
    const int32_t l = abs(left[i] - dc_left);
    const int32_t r = abs(right[i] - dc_right);
    if (l > peak_left) peak_left = l;
    if (r > peak_right) peak_right = r;
  }
  g_peak_left = peak_left;
  g_peak_right = peak_right;
  g_kept_right = peak_right > peak_left;
  g_dc = g_kept_right ? dc_right : dc_left;
  if (g_kept_right) memmove(left, right, frames * sizeof(int16_t));
  uint32_t clipped = 0;
  for (size_t i = 0; i < frames; ++i) {
    if (left[i] >= 32767 || left[i] <= -32768) ++clipped;
  }
  g_clipped = clipped;
  g_count = frames;
  g_error = err;
  g_have = err == ESP_OK && frames > 0;
  Serial.printf("[Mic] test recording: %s, %u samples at %u Hz, peak left %ld right %ld, kept %s, dc %ld, clipped %u\n",
                esp_err_to_name(err), static_cast<unsigned>(frames), static_cast<unsigned>(g_rate),
                static_cast<long>(peak_left), static_cast<long>(peak_right), g_kept_right ? "right" : "left",
                static_cast<long>(g_dc), static_cast<unsigned>(clipped));
  g_busy = false;
  vTaskDelete(nullptr);
}

}  // namespace

bool start(uint32_t rate_hz, uint32_t seconds) {
  if (g_busy) return false;
  if (rate_hz < 8000 || rate_hz > 48000) return false;
  if (seconds < 1) seconds = 1;
  if (seconds > kMaxSeconds) seconds = kMaxSeconds;
  const size_t frames = static_cast<size_t>(rate_hz) * seconds;
  if (frames * 2 > g_capacity) {
    if (g_samples) heap_caps_free(g_samples);
    g_capacity = 0;
    g_samples = static_cast<int16_t*>(
        heap_caps_malloc(frames * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!g_samples) return false;
    g_capacity = frames * 2;
  }
  g_have = false;
  g_count = 0;
  g_rate = rate_hz;
  g_want_frames = frames;
  g_busy = true;
  if (xTaskCreate(task, "mic_test", 4096, nullptr, tskIDLE_PRIORITY + 3, nullptr) != pdPASS) {
    g_busy = false;
    return false;
  }
  return true;
}

bool busy() { return g_busy; }

bool get(const int16_t** samples, size_t* count, uint32_t* rate_hz) {
  if (g_busy || !g_have) return false;
  *samples = g_samples;
  *count = g_count;
  *rate_hz = g_rate;
  return true;
}

void describe(char* out, size_t out_size) {
  snprintf(out, out_size,
           "{\"busy\":%s,\"ready\":%s,\"error\":\"%s\",\"rate\":%u,\"samples\":%u,"
           "\"peak_left_pct\":%ld,\"peak_right_pct\":%ld,\"kept\":\"%s\",\"dc\":%ld,\"clipped\":%u}",
           g_busy ? "true" : "false", (!g_busy && g_have) ? "true" : "false", esp_err_to_name(g_error),
           static_cast<unsigned>(g_rate), static_cast<unsigned>(g_count),
           static_cast<long>(g_peak_left * 100 / 32767), static_cast<long>(g_peak_right * 100 / 32767),
           g_kept_right ? "right" : "left", static_cast<long>(g_dc), static_cast<unsigned>(g_clipped));
}

void wavHeader(uint8_t out[kWavHeaderBytes], uint32_t data_bytes, uint32_t rate_hz) {
  auto put32 = [&](size_t at, uint32_t v) {
    out[at] = v & 0xFF;
    out[at + 1] = (v >> 8) & 0xFF;
    out[at + 2] = (v >> 16) & 0xFF;
    out[at + 3] = (v >> 24) & 0xFF;
  };
  auto put16 = [&](size_t at, uint16_t v) {
    out[at] = v & 0xFF;
    out[at + 1] = (v >> 8) & 0xFF;
  };
  memcpy(out, "RIFF", 4);
  put32(4, 36 + data_bytes);
  memcpy(out + 8, "WAVEfmt ", 8);
  put32(16, 16);
  put16(20, 1);
  put16(22, 1);
  put32(24, rate_hz);
  put32(28, rate_hz * 2);
  put16(32, 2);
  put16(34, 16);
  memcpy(out + 36, "data", 4);
  put32(40, data_bytes);
}

}  // namespace mic_capture

#endif
