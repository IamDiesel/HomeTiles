#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_probe.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>
#include <mbedtls/platform.h>

// LVGL's bundled lodepng (its header does not compile as C++ here).
extern "C" unsigned lodepng_decode32(unsigned char** out, unsigned* w, unsigned* h, const unsigned char* in,
                                     size_t insize);

namespace map_probe {
namespace {

constexpr size_t kMaxBytes = 96 * 1024;
// OSM tile usage policy: a User-Agent that names the application.
constexpr const char* kUserAgent = "HomeTiles-185C/0.9 (private home dashboard)";

void* psramCalloc(size_t count, size_t size) {
  void* ptr = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return ptr ? ptr : heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void* internalCalloc(size_t count, size_t size) {
  return heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void tlsFree(void* ptr) { heap_caps_free(ptr); }

enum : uint8_t { kIdle, kFetching, kFetched, kDone };
volatile uint8_t g_state = kIdle;
uint8_t g_z = 0;
uint32_t g_x = 0, g_y = 0;
uint8_t* g_png = nullptr;
size_t g_png_bytes = 0;
int g_http = 0;
uint32_t g_fetch_ms = 0, g_decode_ms = 0;
uint32_t g_internal_before = 0, g_internal_low = 0, g_psram_before = 0, g_psram_low = 0;
unsigned g_decode_error = 0, g_w = 0, g_h = 0;
uint32_t g_stack_left = 0;

void task(void*) {
  const uint32_t started_ms = millis();
  g_internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  g_psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  uint32_t internal_low = g_internal_before, psram_low = g_psram_before;
  auto sample = [&]() {
    const uint32_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const uint32_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (internal < internal_low) internal_low = internal;
    if (psram < psram_low) psram_low = psram;
  };
  g_http = 0;
  g_png_bytes = 0;
  const bool psram_tls = mbedtls_platform_set_calloc_free(psramCalloc, tlsFree) == 0;
  {
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(10);
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(10000);
    http.setUserAgent(kUserAgent);
    char url[96];
    snprintf(url, sizeof(url), "https://tile.openstreetmap.org/%u/%lu/%lu.png", static_cast<unsigned>(g_z),
             static_cast<unsigned long>(g_x), static_cast<unsigned long>(g_y));
    if (http.begin(client, url)) {
      g_http = http.GET();
      sample();
      if (g_http == 200 && g_png) {
        auto* stream = http.getStreamPtr();
        const int total = http.getSize();
        const uint32_t deadline = millis() + 10000;
        while (stream && g_png_bytes < kMaxBytes && millis() < deadline && (total < 0 || g_png_bytes < static_cast<size_t>(total))) {
          const int got = stream->read(g_png + g_png_bytes, kMaxBytes - g_png_bytes);
          if (got > 0) g_png_bytes += static_cast<size_t>(got);
          else if (!stream->connected()) break;
          else vTaskDelay(pdMS_TO_TICKS(5));
          sample();
        }
      }
      http.end();
    }
    sample();
  }
  if (psram_tls) mbedtls_platform_set_calloc_free(internalCalloc, tlsFree);
  g_internal_low = internal_low;
  g_psram_low = psram_low;
  g_fetch_ms = millis() - started_ms;
  g_stack_left = uxTaskGetStackHighWaterMark(nullptr);
  Serial.printf("[MapProbe] fetch: HTTP %d, %u bytes in %lu ms, internal %lu -> low %lu, stack left %lu\n", g_http,
                static_cast<unsigned>(g_png_bytes), static_cast<unsigned long>(g_fetch_ms),
                static_cast<unsigned long>(g_internal_before), static_cast<unsigned long>(internal_low),
                static_cast<unsigned long>(g_stack_left));
  g_state = kFetched;
  vTaskDelete(nullptr);
}

}  // namespace

bool start(uint8_t z, uint32_t x, uint32_t y) {
  if (g_state == kFetching) return false;
  if (!g_png) g_png = static_cast<uint8_t*>(heap_caps_malloc(kMaxBytes, MALLOC_CAP_SPIRAM));
  if (!g_png) return false;
  g_z = z;
  g_x = x;
  g_y = y;
  g_w = g_h = 0;
  g_decode_error = 0;
  g_decode_ms = 0;
  g_state = kFetching;
  if (xTaskCreate(task, "map_probe", 12288, nullptr, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
    g_state = kIdle;
    return false;
  }
  return true;
}

void describe(char* out, size_t out_size) {
  if (g_state == kFetched) {
    // lodepng allocates from LVGL's heap: loop task only.
    if (g_http == 200 && g_png_bytes) {
      const uint32_t started_ms = millis();
      unsigned char* pixels = nullptr;
      g_decode_error = lodepng_decode32(&pixels, &g_w, &g_h, g_png, g_png_bytes);
      g_decode_ms = millis() - started_ms;
      if (pixels) lv_free(pixels);
    }
    g_state = kDone;
  }
  snprintf(out, out_size,
           "{\"state\":%u,\"http\":%d,\"bytes\":%u,\"fetch_ms\":%lu,\"decode_ms\":%lu,\"decode_error\":%u,"
           "\"width\":%u,\"height\":%u,\"internal_before\":%lu,\"internal_low\":%lu,\"psram_before\":%lu,"
           "\"psram_low\":%lu,\"stack_left\":%lu}",
           static_cast<unsigned>(g_state), g_http, static_cast<unsigned>(g_png_bytes),
           static_cast<unsigned long>(g_fetch_ms), static_cast<unsigned long>(g_decode_ms), g_decode_error, g_w, g_h,
           static_cast<unsigned long>(g_internal_before), static_cast<unsigned long>(g_internal_low),
           static_cast<unsigned long>(g_psram_before), static_cast<unsigned long>(g_psram_low),
           static_cast<unsigned long>(g_stack_left));
}

}  // namespace map_probe

#endif
