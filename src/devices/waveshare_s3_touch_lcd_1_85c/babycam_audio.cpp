#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_audio.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include "src/audio/speaker.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_talk.h"

namespace babycam_audio {
namespace {

constexpr uint32_t kRate = 44100;
constexpr uint16_t kListenPort = 50001;
// One second of ring; playback starts at 120 ms and anything beyond 400 ms
// is dropped so the sound never lags the picture for long.
constexpr size_t kRingSamples = 44100;
constexpr size_t kStartSamples = kRate * 120 / 1000;
constexpr size_t kMaxLagSamples = kRate * 400 / 1000;
constexpr uint32_t kLogMs = 10000;

int16_t* g_ring = nullptr;
volatile size_t g_write = 0;  // audio task
volatile size_t g_read = 0;   // speaker worker
volatile bool g_playing = false;
volatile bool g_want = false;
volatile bool g_running = false;
volatile uint32_t g_underruns = 0;
bool g_enabled = true;

inline size_t fill() { return (g_write + kRingSamples - g_read) % kRingSamples; }

size_t feed(void*, int16_t* out, size_t max_frames) {
  size_t have = fill();
  if (!g_playing) {
    if (have < kStartSamples) {
      vTaskDelay(pdMS_TO_TICKS(5));
      return 0;
    }
    g_playing = true;
  }
  if (have == 0) {
    g_playing = false;
    ++g_underruns;
    return 0;
  }
  const size_t take = have < max_frames ? have : max_frames;
  size_t read = g_read;
  const bool mute = babycam_talk::active();
  for (size_t i = 0; i < take; ++i) {
    out[i] = mute ? 0 : g_ring[read];
    read = (read + 1) % kRingSamples;
  }
  g_read = read;
  return take;
}

int command(bool play) {
  char body[128];
  snprintf(body, sizeof(body), "{\"audioBabyCompressed\":false,\"ip\":\"%s\",\"status\":\"%s\"}",
           WiFi.localIP().toString().c_str(), play ? "PLAY" : "STOP");
  return babycam_talk::postJson("/api/v1/audio/baby/start-stop", body);
}

void task(void*) {
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in local = {};
  local.sin_family = AF_INET;
  local.sin_port = htons(kListenPort);
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  bool ok = fd >= 0 && bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0;
  if (ok) {
    const timeval timeout = {0, 200000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  }
  const int play_code = ok ? command(true) : 0;
  Serial.printf("[BabyCam] sound: socket %s, PLAY HTTP %d\n", ok ? "ok" : "failed", play_code);
  ok = ok && play_code == 200;
  if (ok) {
    g_read = g_write = 0;
    g_playing = false;
    ok = speaker::playFeed(feed, nullptr, kRate);
    if (!ok) Serial.println("[BabyCam] sound: speaker refused the feed");
  }
  uint32_t packets = 0;
  uint32_t dropped = 0;
  uint32_t log_ms = millis();
  int16_t packet[512];
  while (ok && g_want) {
    const int got = recv(fd, packet, sizeof(packet), 0);
    if (got >= 2) {
      const size_t samples = static_cast<size_t>(got) / sizeof(int16_t);
      // Too far behind: the oldest sound makes room.
      if (fill() + samples > kMaxLagSamples) {
        g_read = (g_write + kRingSamples - kStartSamples) % kRingSamples;
        ++dropped;
      }
      size_t write = g_write;
      for (size_t i = 0; i < samples; ++i) {
        g_ring[write] = packet[i];
        write = (write + 1) % kRingSamples;
      }
      g_write = write;
      ++packets;
    }
    const uint32_t now = millis();
    if (now - log_ms >= kLogMs) {
      Serial.printf("[BabyCam] sound: %u packets, %u catch-ups, %u underruns in %u s\n",
                    static_cast<unsigned>(packets), static_cast<unsigned>(dropped),
                    static_cast<unsigned>(g_underruns), static_cast<unsigned>((now - log_ms) / 1000U));
      packets = dropped = 0;
      g_underruns = 0;
      log_ms = now;
    }
  }
  speaker::stopFeed();
  if (play_code == 200) command(false);
  if (fd >= 0) close(fd);
  g_running = false;
  vTaskDelete(nullptr);
}

}  // namespace

bool enabled() {
  static bool loaded = false;
  if (!loaded) {
    ::Preferences prefs;
    if (prefs.begin("babycam", true)) {
      g_enabled = prefs.getBool("sound", true);
      prefs.end();
    }
    loaded = true;
  }
  return g_enabled;
}

bool setEnabled(bool on) {
  enabled();
  ::Preferences prefs;
  if (!prefs.begin("babycam", false)) return false;
  prefs.putBool("sound", on);
  prefs.end();
  g_enabled = on;
  return true;
}

void setEnabledNow(bool on) {
  enabled();
  g_enabled = on;
}

void start() {
  if (!enabled()) return;
  g_want = true;
  if (g_running) return;
  if (!g_ring) {
    g_ring = static_cast<int16_t*>(heap_caps_malloc(kRingSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM));
    if (!g_ring) return;
  }
  g_running = true;
  if (xTaskCreate(task, "babycam_snd", 6144, nullptr, tskIDLE_PRIORITY + 4, nullptr) != pdPASS) {
    g_running = false;
  }
}

void stop() { g_want = false; }

bool active() { return g_running; }

}  // namespace babycam_audio

#endif
