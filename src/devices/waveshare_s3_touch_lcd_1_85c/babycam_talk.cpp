#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_talk.h"

#include <Arduino.h>
#include <ArduinoJson.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_audio.h"
#include "src/types/camera/camera_entries.h"
#include <HTTPClient.h>
#include <Preferences.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/voice_filter.h"
#include <WiFi.h>
#include <WiFiUdp.h>
#include <driver/i2s_std.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/mic_capture.h"

namespace babycam_talk {
namespace {

constexpr uint32_t kRate = 44100;
// The camera app reads at most 500 bytes of a packet.
constexpr size_t kPacketSamples = 250;
constexpr uint16_t kHttpPort = 8080;
constexpr uint16_t kDefaultTalkPort = 50003;
constexpr uint32_t kHttpTimeoutMs = 1500;
constexpr uint32_t kMaxTalkMs = 120000;
constexpr gpio_num_t kBclk = GPIO_NUM_15;
constexpr gpio_num_t kWs = GPIO_NUM_2;
constexpr gpio_num_t kDin = GPIO_NUM_39;
constexpr int kShift = 14;

char g_ip[16] = {};
// The microphone's gain when talking (camera_entries.h, the entry's option).
volatile uint8_t g_gain = 4;
// The voice filter when talking (the entry's ",filter").
volatile bool g_filter = false;
bool g_ip_loaded = false;
char g_uuid[37] = {};
volatile bool g_want = false;
volatile bool g_running = false;

struct Stats {
  uint32_t started_ms = 0;
  uint32_t duration_ms = 0;
  uint32_t packets = 0;
  uint32_t send_failed = 0;
  int32_t peak = 0;
  int online_code = 0;
  int play_code = 0;
  int stop_code = 0;
  uint16_t port = kDefaultTalkPort;
  esp_err_t mic_error = ESP_OK;
};
Stats g_stats;

void loadIp() {
  if (g_ip_loaded) return;
  ::Preferences prefs;
  if (prefs.begin("babycam", true)) {
    prefs.getString("ip", g_ip, sizeof(g_ip));
    prefs.end();
  }
  g_ip_loaded = true;
}

// A stable UUID in v4 layout from the chip's MAC address.
const char* uuid() {
  if (g_uuid[0]) return g_uuid;
  uint8_t mac[6] = {};
  esp_efuse_mac_get_default(mac);
  snprintf(g_uuid, sizeof(g_uuid), "48544c53-%02x%02x-4%01x%02x-a%01x%02x-%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2] & 0x0F, mac[3], mac[4] & 0x0F, mac[5], mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
  return g_uuid;
}

int post(const char* path, const char* body) {
  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(kHttpTimeoutMs);
  http.setConnectTimeout(kHttpTimeoutMs);
  char url[96];
  snprintf(url, sizeof(url), "http://%s:%u%s", g_ip, static_cast<unsigned>(kHttpPort), path);
  if (!http.begin(url)) return -1001;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("uuid", uuid());
  http.addHeader("versionApp", "2.48");
  const int code = http.POST(String(body));
  http.end();
  return code;
}

// The camera's parent audio port from its status, kDefaultTalkPort without.
uint16_t talkPort() {
  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(kHttpTimeoutMs);
  http.setConnectTimeout(kHttpTimeoutMs);
  char url[96];
  snprintf(url, sizeof(url), "http://%s:%u/api/v1/status?fast=true", g_ip, static_cast<unsigned>(kHttpPort));
  uint16_t port = kDefaultTalkPort;
  if (!http.begin(url)) return port;
  http.addHeader("uuid", uuid());
  http.addHeader("versionApp", "2.48");
  if (http.GET() == 200) {
    const String body = http.getString();
    const int at = body.indexOf("\"audioParentPlayerPort\"");
    if (at >= 0) {
      const int colon = body.indexOf(':', at);
      const long value = colon >= 0 ? body.substring(colon + 1).toInt() : 0;
      if (value > 0 && value <= 65535) port = static_cast<uint16_t>(value);
    }
  }
  http.end();
  return port;
}

void task(void*) {
  Stats stats;
  stats.started_ms = millis();
  const String own_ip = WiFi.localIP().toString();
  char body[160];
  stats.online_code = signIn();
  stats.port = talkPort();

  // The microphone starts while the camera opens its player.
  i2s_chan_handle_t rx = nullptr;
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  esp_err_t err = i2s_new_channel(&chan, nullptr, &rx);
  if (err == ESP_OK) {
    i2s_std_config_t config = {};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kRate);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
    // The microphone answers in the right slot (test recording 2026-12-13).
    config.slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = kBclk;
    config.gpio_cfg.ws = kWs;
    config.gpio_cfg.dout = I2S_GPIO_UNUSED;
    config.gpio_cfg.din = kDin;
    err = i2s_channel_init_std_mode(rx, &config);
    if (err == ESP_OK) err = i2s_channel_enable(rx);
  }
  stats.mic_error = err;

  if (err == ESP_OK && stats.online_code == 200) {
    snprintf(body, sizeof(body), "{\"ip\":\"%s\",\"status\":\"PLAY\"}", own_ip.c_str());
    stats.play_code = post("/api/v1/audio/parents/start-stop", body);
  }

  if (err == ESP_OK && stats.play_code == 200) {
    WiFiUDP udp;
    IPAddress target;
    target.fromString(g_ip);
    static int32_t raw[kPacketSamples];
    static int16_t pcm[kPacketSamples];
    int32_t dc = 0;  // slow high-pass against the microphone's offset
    int32_t envelope = 0;
    const bool filter = g_filter;
    VoiceFilter voice(static_cast<float>(kRate));
    constexpr int32_t kLimit = 26000;
    while (g_want && millis() - stats.started_ms < kMaxTalkMs) {
      size_t got = 0;
      if (i2s_channel_read(rx, raw, sizeof(raw), &got, pdMS_TO_TICKS(500)) != ESP_OK) break;
      const size_t count = got / sizeof(int32_t);
      for (size_t i = 0; i < count; ++i) {
        int32_t value = raw[i] >> kShift;
        dc += (value - dc) / 256;
        value -= dc;
        if (filter) value = static_cast<int32_t>(voice.process(static_cast<float>(value)));
        // The gain gives way to loud passages instead of clipping them (user
        // 2026-12-13: distorted from gain 2 on): an envelope with instant
        // attack and ~0.1 s release keeps the peaks below kLimit.
        const int32_t magnitude = value < 0 ? -value : value;
        envelope -= envelope >> 12;
        if (magnitude > envelope) envelope = magnitude;
        int32_t scale = static_cast<int32_t>(g_gain) << 8;
        if (envelope * static_cast<int32_t>(g_gain) > kLimit) scale = (kLimit << 8) / envelope;
        value = (value * scale) >> 8;
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        pcm[i] = static_cast<int16_t>(value);
        const int32_t level = value < 0 ? -value : value;
        if (level > stats.peak) stats.peak = level;
      }
      if (!count) continue;
      const bool sent = udp.beginPacket(target, stats.port) &&
                        udp.write(reinterpret_cast<const uint8_t*>(pcm), count * sizeof(int16_t)) &&
                        udp.endPacket();
      ++stats.packets;
      if (!sent) ++stats.send_failed;
    }
    udp.stop();
    snprintf(body, sizeof(body), "{\"ip\":\"%s\",\"status\":\"STOP\"}", own_ip.c_str());
    stats.stop_code = post("/api/v1/audio/parents/start-stop", body);
  }
  if (rx) {
    i2s_channel_disable(rx);
    i2s_del_channel(rx);
  }
  stats.duration_ms = millis() - stats.started_ms;
  g_stats = stats;
  Serial.printf("[BabyCam] talk ended: online %d, play %d, stop %d, port %u, mic %s, %u packets in %u ms, "
                "%u send errors, peak %ld %%\n",
                stats.online_code, stats.play_code, stats.stop_code, static_cast<unsigned>(stats.port),
                esp_err_to_name(stats.mic_error), static_cast<unsigned>(stats.packets),
                static_cast<unsigned>(stats.duration_ms), static_cast<unsigned>(stats.send_failed),
                static_cast<long>(stats.peak * 100 / 32767));
  g_want = false;
  g_running = false;
  vTaskDelete(nullptr);
}

}  // namespace

const char* clientUuid() { return uuid(); }

int postJson(const char* path, const char* body) {
  loadIp();
  if (!g_ip[0] || WiFi.status() != WL_CONNECTED) return -1000;
  return post(path, body);
}

int signIn() {
  loadIp();
  if (!g_ip[0] || WiFi.status() != WL_CONNECTED) return -1000;
  char body[160];
  snprintf(body, sizeof(body), "{\"deviceName\":\"HomeTiles\",\"ip\":\"%s\",\"uuidClient\":\"%s\"}",
           WiFi.localIP().toString().c_str(), uuid());
  return post("/api/v1/client/online", body);
}

namespace {
volatile int g_view_request = 0;
}
void requestView(bool open) { g_view_request = open ? 1 : 2; }
void requestFullView() { g_view_request = 3; }
char g_view_entity[320] = "babycam.direct";
void setViewEntity(const char* entity) { snprintf(g_view_entity, sizeof(g_view_entity), "%s", entity && entity[0] ? entity : "babycam.direct"); }
const char* viewEntity() { return g_view_entity; }
int takeViewRequest() {
  const int request = g_view_request;
  g_view_request = 0;
  return request;
}

namespace {

constexpr uint32_t kRestoreDelayMs = 4000;
bool g_low_res_loaded = false;
bool g_low_res = false;
// The rows wanted while shown (an entry's ",res<n>"); 0: the smallest.
uint16_t g_rows = 0;
// The resolution the camera had before lowResBegin() changed it (0: nothing
// to give back), and a counter that cancels a waiting restore.
uint16_t g_restore_w = 0;
uint16_t g_restore_h = 0;
volatile uint32_t g_low_res_generation = 0;
volatile bool g_owed_dirty = false;

bool setResolution(uint16_t width, uint16_t height) {
  char body[96];
  snprintf(body, sizeof(body), "{\"forceChangeResolution\":true,\"width\":%u,\"height\":%u}",
           static_cast<unsigned>(width), static_cast<unsigned>(height));
  const int code = post("/api/v1/camera/change-resolution", body);
  Serial.printf("[BabyCam] resolution %ux%u: HTTP %d\n", static_cast<unsigned>(width),
                static_cast<unsigned>(height), code);
  return code == 200;
}

bool parseResolution(const char* text, uint16_t* width, uint16_t* height) {
  unsigned w = 0, h = 0;
  if (!text || sscanf(text, "%ux%u", &w, &h) != 2 || !w || !h || w > 8192 || h > 8192) return false;
  *width = static_cast<uint16_t>(w);
  *height = static_cast<uint16_t>(h);
  return true;
}

// What is owed to the camera also survives a restart of the panel (flashed
// while the picture ran, 2026-12-13: the camera stayed at 320 x 240).
void storeOwed(uint16_t width, uint16_t height) {
  ::Preferences prefs;
  if (!prefs.begin("babycam", false)) return;
  prefs.putUInt("owed", (static_cast<uint32_t>(width) << 16) | height);
  prefs.end();
}

void loadOwed() {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  ::Preferences prefs;
  if (!prefs.begin("babycam", true)) return;
  const uint32_t owed = prefs.getUInt("owed", 0);
  prefs.end();
  if (owed && !g_restore_w) {
    g_restore_w = static_cast<uint16_t>(owed >> 16);
    g_restore_h = static_cast<uint16_t>(owed & 0xFFFF);
  }
}

void restoreTask(void* context) {
  const uint32_t generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
  vTaskDelay(pdMS_TO_TICKS(kRestoreDelayMs));
  if (generation == g_low_res_generation && g_restore_w) {
    if (setResolution(g_restore_w, g_restore_h)) {
      g_restore_w = g_restore_h = 0;
      storeOwed(0, 0);
    }
  }
  vTaskDelete(nullptr);
}

}  // namespace

bool lowResEnabled() {
  if (!g_low_res_loaded) {
    ::Preferences prefs;
    if (prefs.begin("babycam", true)) {
      g_low_res = prefs.getBool("lowres", false);
      prefs.end();
    }
    g_low_res_loaded = true;
  }
  return g_low_res;
}

bool setLowResEnabled(bool enabled) {
  ::Preferences prefs;
  if (!prefs.begin("babycam", false)) return false;
  prefs.putBool("lowres", enabled);
  prefs.end();
  g_low_res = enabled;
  g_low_res_loaded = true;
  return true;
}

void lowResBegin() {
  // A restore still waiting is cancelled either way; what it would give back
  // stays remembered.
  ++g_low_res_generation;
  loadOwed();
  if (!lowResEnabled()) return;
  loadIp();
  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(kHttpTimeoutMs);
  http.setConnectTimeout(kHttpTimeoutMs);
  char url[96];
  snprintf(url, sizeof(url), "http://%s:%u/api/v1/status?fast=true", g_ip, static_cast<unsigned>(kHttpPort));
  if (!http.begin(url)) return;
  http.addHeader("uuid", uuid());
  http.addHeader("versionApp", "2.48");
  uint16_t now_w = 0, now_h = 0, small_w = 0, small_h = 0, fit_w = 0, fit_h = 0;
  if (http.GET() == 200) {
    DynamicJsonDocument doc(8192);
    if (!deserializeJson(doc, http.getString())) {
      parseResolution(doc["resolution"] | "", &now_w, &now_h);
      for (JsonVariantConst entry : doc["resolutions"].as<JsonArrayConst>()) {
        uint16_t w = 0, h = 0;
        if (!parseResolution(entry | "", &w, &h)) continue;
        const uint32_t area = static_cast<uint32_t>(w) * h;
        if (!small_w || area < static_cast<uint32_t>(small_w) * small_h) {
          small_w = w;
          small_h = h;
        }
        // The one with the most rows of at most those wanted (the Web Admin
        // offers the camera's own by their rows), the wider of two alike.
        if (g_rows && h <= g_rows && (h > fit_h || (h == fit_h && w > fit_w))) {
          fit_w = w;
          fit_h = h;
        }
      }
    }
  }
  http.end();
  // None that small: the smallest.
  if (fit_w) {
    small_w = fit_w;
    small_h = fit_h;
  }
  if (!now_w || !small_w || (now_w == small_w && now_h == small_h)) return;
  if (!setResolution(small_w, small_h)) return;
  if (!g_restore_w) {
    g_restore_w = now_w;
    g_restore_h = now_h;
    // Written by the loop task: this one's stack is in PSRAM, where a flash
    // write asserts (cache_utils.c:127, 2026-12-13).
    g_owed_dirty = true;
  }
}

// The camera's resolutions as last asked, "<ip>|<w>x<h>,<w>x<h>,..." in NVS
// "sizes": the Web Admin's choice shows them while the app is not running.
bool resolutions(const char* ip, bool refresh, char* out, size_t out_size) {
  if (!out || !out_size) return false;
  out[0] = '\0';
  if (!ip || !ip[0] || strlen(ip) > 15) return false;
  ::Preferences prefs;
  if (refresh) {
    if (strcmp(cameraIp(), ip) != 0 && !setCameraIp(ip)) return false;
    if (signIn() != 200) return false;
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(kHttpTimeoutMs);
    http.setConnectTimeout(kHttpTimeoutMs);
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%u/api/v1/status?fast=true", g_ip, static_cast<unsigned>(kHttpPort));
    if (!http.begin(url)) return false;
    http.addHeader("uuid", uuid());
    http.addHeader("versionApp", "2.48");
    String list;
    if (http.GET() == 200) {
      DynamicJsonDocument doc(8192);
      if (!deserializeJson(doc, http.getString())) {
        for (JsonVariantConst entry : doc["resolutions"].as<JsonArrayConst>()) {
          uint16_t w = 0, h = 0;
          if (!parseResolution(entry | "", &w, &h) || list.length() > 180) continue;
          if (list.length()) list += ',';
          list += String(w) + 'x' + String(h);
        }
      }
    }
    http.end();
    if (!list.length()) return false;
    if (prefs.begin("babycam", false)) {
      prefs.putString("sizes", String(ip) + '|' + list);
      prefs.end();
    }
    snprintf(out, out_size, "%s", list.c_str());
    return true;
  }
  if (!prefs.begin("babycam", true)) return false;
  const String stored = prefs.getString("sizes", "");
  prefs.end();
  const int bar = stored.indexOf('|');
  if (bar <= 0 || stored.substring(0, bar) != ip) return false;
  snprintf(out, out_size, "%s", stored.c_str() + bar + 1);
  return out[0] != '\0';
}

void serviceLoop() {
  // Everything stored is read here once: the camera task's stack is in PSRAM,
  // where also a flash read asserts (cache_utils.c:127, 2026-12-13).
  static bool preloaded = false;
  if (!preloaded) {
    preloaded = true;
    loadIp();
    lowResEnabled();
    loadOwed();
    babycam_audio::enabled();
  }
  if (!g_owed_dirty) return;
  g_owed_dirty = false;
  if (g_restore_w) storeOwed(g_restore_w, g_restore_h);
}

void useEntity(const char* entity) {
  char ip[16];
  bool low_res = false, mute = false;
  uint8_t gain = camera_entries::kBabycamGain;
  uint16_t rows = 0;
  bool filter = false;
  if (!camera_entries::parse_babycam_entity(entity, ip, low_res, mute, gain, rows, filter)) return;
  g_filter = filter;
  g_rows = rows;
  low_res = low_res || rows;
  g_gain = gain;
  if (strcmp(cameraIp(), ip) != 0) setCameraIp(ip);
  g_low_res = low_res;
  g_low_res_loaded = true;
  babycam_audio::setEnabledNow(!mute);
}

void lowResEnd() {
  if (!g_restore_w) return;
  const uint32_t generation = ++g_low_res_generation;
  xTaskCreate(restoreTask, "babycam_res", 6144, reinterpret_cast<void*>(static_cast<uintptr_t>(generation)),
              tskIDLE_PRIORITY + 1, nullptr);
}

const char* cameraIp() {
  loadIp();
  return g_ip;
}

bool setCameraIp(const char* ip) {
  IPAddress parsed;
  const bool clear = !ip || !ip[0];
  if (!clear && (strlen(ip) >= sizeof(g_ip) || !parsed.fromString(ip))) return false;
  ::Preferences prefs;
  if (!prefs.begin("babycam", false)) return false;
  if (clear) {
    prefs.remove("ip");
    g_ip[0] = '\0';
  } else {
    prefs.putString("ip", ip);
    snprintf(g_ip, sizeof(g_ip), "%s", ip);
  }
  prefs.end();
  g_ip_loaded = true;
  return true;
}

bool start() {
  loadIp();
  if (!g_ip[0] || g_running || mic_capture::busy() || WiFi.status() != WL_CONNECTED) return false;
  g_want = true;
  g_running = true;
  if (xTaskCreate(task, "babycam_talk", 8192, nullptr, tskIDLE_PRIORITY + 3, nullptr) != pdPASS) {
    g_want = false;
    g_running = false;
    return false;
  }
  Serial.println("[BabyCam] talk started");
  return true;
}

void stop() { g_want = false; }

bool active() { return g_running; }

void describe(char* out, size_t out_size) {
  loadIp();
  const Stats& s = g_stats;
  snprintf(out, out_size,
           "{\"camera_ip\":\"%s\",\"uuid\":\"%s\",\"low_res\":%s,\"active\":%s,\"last\":{\"online\":%d,\"play\":%d,\"stop\":%d,"
           "\"port\":%u,\"mic\":\"%s\",\"packets\":%u,\"ms\":%u,\"send_failed\":%u,\"peak_pct\":%ld}}",
           g_ip, uuid(), lowResEnabled() ? "true" : "false", g_running ? "true" : "false", s.online_code, s.play_code, s.stop_code,
           static_cast<unsigned>(s.port), esp_err_to_name(s.mic_error), static_cast<unsigned>(s.packets),
           static_cast<unsigned>(s.duration_ms), static_cast<unsigned>(s.send_failed),
           static_cast<long>(s.peak * 100 / 32767));
}

}  // namespace babycam_talk

#endif
