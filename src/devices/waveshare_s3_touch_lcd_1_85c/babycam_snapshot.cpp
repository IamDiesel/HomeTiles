#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_snapshot.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_fetch.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_talk.h"
#include "src/video/reduced_jpeg.h"

namespace babycam_snapshot {
namespace {

constexpr size_t kMaxJpegBytes = 200 * 1024;
constexpr size_t kWorkBytes = 4096;
constexpr uint8_t kQuality = 35;
constexpr uint16_t kPort = 8080;
constexpr uint32_t kStallMs = 5000;

enum : uint8_t { kIdle, kWorking, kDone };
volatile uint8_t g_state = kIdle;
uint16_t g_w = 0, g_h = 0;
uint8_t g_fit = 0;
uint16_t* g_result = nullptr;

struct Source {
  const uint8_t* data;
  size_t length;
  size_t position;
  uint16_t* pixels;  // the reduced picture
  uint16_t width;
  uint16_t height;
};

size_t readInput(JDEC* decoder, uint8_t* buffer, size_t bytes) {
  Source* source = static_cast<Source*>(decoder->device);
  const size_t left = source->length - source->position;
  const size_t take = bytes < left ? bytes : left;
  if (buffer && take) memcpy(buffer, source->data + source->position, take);
  source->position += take;
  return take;
}

// The decoder's blocks in B, G, R bytes into the reduced picture.
int writeBlock(JDEC* decoder, void* bitmap, JRECT* rect) {
  Source* source = static_cast<Source*>(decoder->device);
  const uint8_t* pixel = static_cast<const uint8_t*>(bitmap);
  for (unsigned y = rect->top; y <= rect->bottom; ++y) {
    for (unsigned x = rect->left; x <= rect->right; ++x, pixel += 3) {
      if (x >= source->width || y >= source->height) continue;
      source->pixels[static_cast<size_t>(y) * source->width + x] =
          static_cast<uint16_t>(((pixel[2] >> 3) << 11) | ((pixel[1] >> 2) << 5) | (pixel[0] >> 3));
    }
  }
  return 1;
}

// `source` scaled into w x h: filling it (the rest cut off) or whole on black.
uint16_t* scaled(const Source& source, uint16_t w, uint16_t h, uint8_t fit) {
  uint16_t* out = static_cast<uint16_t*>(heap_caps_malloc(static_cast<size_t>(w) * h * 2U, MALLOC_CAP_SPIRAM));
  if (!out) return nullptr;
  // Source pixels per output pixel, 16.16.
  const uint32_t step_x = (static_cast<uint32_t>(source.width) << 16) / w;
  const uint32_t step_y = (static_cast<uint32_t>(source.height) << 16) / h;
  const bool fill = fit == 0;
  const uint32_t step = fill ? (step_x < step_y ? step_x : step_y) : (step_x > step_y ? step_x : step_y);
  const int32_t shown_w = static_cast<int32_t>((static_cast<uint64_t>(source.width) << 16) / step);
  const int32_t shown_h = static_cast<int32_t>((static_cast<uint64_t>(source.height) << 16) / step);
  const int32_t left = (static_cast<int32_t>(w) - shown_w) / 2;
  const int32_t top = (static_cast<int32_t>(h) - shown_h) / 2;
  for (int32_t y = 0; y < h; ++y) {
    const int32_t sy = static_cast<int32_t>((static_cast<int64_t>(y - top) * step) >> 16);
    uint16_t* row = out + static_cast<size_t>(y) * w;
    for (int32_t x = 0; x < w; ++x) {
      const int32_t sx = static_cast<int32_t>((static_cast<int64_t>(x - left) * step) >> 16);
      const bool inside = x >= left && y >= top && sx >= 0 && sy >= 0 && sx < source.width && sy < source.height;
      row[x] = inside ? source.pixels[static_cast<size_t>(sy) * source.width + sx] : 0;
    }
  }
  return out;
}

uint16_t* make(uint16_t w, uint16_t h, uint8_t fit) {
  if (babycam_talk::signIn() != 200) return nullptr;
  uint8_t* jpeg = static_cast<uint8_t*>(heap_caps_malloc(kMaxJpegBytes, MALLOC_CAP_SPIRAM));
  uint8_t* work = static_cast<uint8_t*>(heap_caps_malloc(kWorkBytes, MALLOC_CAP_SPIRAM));
  uint16_t* out = nullptr;
  Source source = {};
  if (jpeg && work) {
    source.length = babycam_fetch::frame(babycam_talk::cameraIp(), kPort, babycam_talk::clientUuid(), kQuality, jpeg,
                                         kMaxJpegBytes, kStallMs, nullptr);
    source.data = jpeg;
    JDEC decoder;
    if (source.length && jd_prepare(&decoder, readInput, work, kWorkBytes, &source) == JDR_OK) {
      // The smallest picture that still covers the tile.
      uint8_t shift = 0;
      while (shift < 3 && (decoder.width >> (shift + 1)) >= w && (decoder.height >> (shift + 1)) >= h) ++shift;
      source.width = decoder.width >> shift;
      source.height = decoder.height >> shift;
      source.pixels = static_cast<uint16_t*>(
          heap_caps_malloc(static_cast<size_t>(source.width) * source.height * 2U, MALLOC_CAP_SPIRAM));
      if (source.pixels && source.width && source.height) {
        const JRESULT result = shift ? reduced_jpeg::decomp(&decoder, writeBlock, shift)
                                     : jd_decomp(&decoder, writeBlock, 0);
        if (result == JDR_OK) out = scaled(source, w, h, fit);
      }
    }
  }
  free(source.pixels);
  free(work);
  free(jpeg);
  return out;
}

void task(void*) {
  const uint32_t started_ms = millis();
  uint16_t* out = make(g_w, g_h, g_fit);
  Serial.printf("[BabyCam] tile picture %ux%u: %s in %lu ms\n", static_cast<unsigned>(g_w),
                static_cast<unsigned>(g_h), out ? "ready" : "failed",
                static_cast<unsigned long>(millis() - started_ms));
  g_result = out;
  g_state = kDone;
  vTaskDelete(nullptr);
}

}  // namespace

bool request(uint16_t width, uint16_t height, uint8_t fit) {
  if (g_state != kIdle || !width || !height || !babycam_talk::cameraIp()[0]) return false;
  g_w = width;
  g_h = height;
  g_fit = fit;
  g_state = kWorking;
  // Its own stack in internal RAM: the sign-in reads and the decoder runs on it.
  if (xTaskCreate(task, "babycam_pic", 8192, nullptr, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
    g_state = kIdle;
    return false;
  }
  return true;
}

uint16_t* take(uint16_t width, uint16_t height, uint8_t fit) {
  if (g_state != kDone) return nullptr;
  uint16_t* result = g_result;
  g_result = nullptr;
  const bool same = width == g_w && height == g_h && fit == g_fit;
  g_state = kIdle;
  if (same) return result;
  free(result);
  return nullptr;
}

}  // namespace babycam_snapshot

#endif
