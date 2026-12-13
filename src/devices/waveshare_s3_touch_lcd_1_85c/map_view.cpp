#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include <cstring>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_view.h"

#include <Arduino.h>
#include <math.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_service.h"
#include "src/types/camera/camera_entries.h"

namespace map_view {
namespace {

constexpr uint8_t kMinZoom = 3;
constexpr uint16_t kEmpty = 0xDEDB;       // a tile that is not there yet
constexpr uint16_t kWhite = 0xFFFF;
constexpr uint16_t kInk = 0x2104;
// One color per entity, in its order (HA blue, orange, green, purple).
constexpr uint16_t kMarkers[kMaxEntities] = {0x1C9F, 0xFC60, 0x2D6A, 0x9A9B};
constexpr uint16_t kZone = 0xFCA0;

struct Canvas {
  uint16_t* pixels;
  int w;
  int h;
  int stride;
};

inline uint16_t blend(uint16_t under, uint16_t over, uint8_t alpha) {
  const uint32_t r = (((over >> 11) & 31) * alpha + ((under >> 11) & 31) * (255 - alpha)) / 255;
  const uint32_t g = (((over >> 5) & 63) * alpha + ((under >> 5) & 63) * (255 - alpha)) / 255;
  const uint32_t b = ((over & 31) * alpha + (under & 31) * (255 - alpha)) / 255;
  return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

// A disc (or, with `inner` > 0, a ring) with a soft edge.
void disc(const Canvas& canvas, float cx, float cy, float radius, float inner, uint16_t color, uint8_t alpha) {
  const int x0 = static_cast<int>(floorf(cx - radius - 1)), x1 = static_cast<int>(ceilf(cx + radius + 1));
  const int y0 = static_cast<int>(floorf(cy - radius - 1)), y1 = static_cast<int>(ceilf(cy + radius + 1));
  for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < canvas.h; ++y) {
    uint16_t* row = canvas.pixels + static_cast<size_t>(y) * canvas.stride;
    for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < canvas.w; ++x) {
      const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
      const float distance = sqrtf(dx * dx + dy * dy);
      float cover = radius + 0.5f - distance;
      if (inner > 0) {
        const float inside = distance - inner + 0.5f;
        if (inside < cover) cover = inside;
      }
      if (cover <= 0) continue;
      if (cover > 1) cover = 1;
      row[x] = blend(row[x], color, static_cast<uint8_t>(alpha * cover));
    }
  }
}

// OpenStreetMap's attribution, 5 x 7 pixels a letter.
struct Glyph {
  char letter;
  uint8_t rows[7];
};
constexpr Glyph kGlyphs[] = {
    {'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}}, {')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
    {'c', {0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E}}, {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'p', {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10}}, {'e', {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}},
    {'n', {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11}}, {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'t', {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06}}, {'r', {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}}, {'a', {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}},
};
constexpr char kAttribution[] = "(c) OpenStreetMap";

void attribution(const Canvas& canvas) {
  const int letters = static_cast<int>(sizeof(kAttribution) - 1);
  const int text_w = letters * 6 - 1;
  const int box_w = text_w + 6, box_h = 11;
  if (canvas.w < box_w || canvas.h < box_h * 3) return;
  const int left = canvas.w - box_w, top = canvas.h - box_h;
  for (int y = top; y < canvas.h; ++y) {
    uint16_t* row = canvas.pixels + static_cast<size_t>(y) * canvas.stride;
    for (int x = left; x < canvas.w; ++x) row[x] = blend(row[x], kWhite, 190);
  }
  int x = left + 3;
  for (int i = 0; i < letters; ++i, x += 6) {
    for (const Glyph& glyph : kGlyphs) {
      if (glyph.letter != kAttribution[i]) continue;
      for (int gy = 0; gy < 7; ++gy) {
        uint16_t* row = canvas.pixels + static_cast<size_t>(top + 2 + gy) * canvas.stride;
        for (int gx = 0; gx < 5; ++gx) {
          if (glyph.rows[gy] & (0x10 >> gx)) row[x + gx] = kInk;
        }
      }
    }
  }
}

// Web Mercator: world pixels at zoom 0 (one 256 pixel tile).
inline double worldX(double lon) { return (lon + 180.0) / 360.0 * map_service::kTilePx; }
inline double worldY(double lat) {
  const double limited = lat > 85.05 ? 85.05 : lat < -85.05 ? -85.05 : lat;
  const double radians = limited * M_PI / 180.0;
  return (1.0 - log(tan(radians) + 1.0 / cos(radians)) / M_PI) / 2.0 * map_service::kTilePx;
}

}  // namespace

bool parse(const char* entity, Spec& spec) {
  spec = Spec();
  if (!is_map(entity)) return false;
  unsigned zoom = 0;
  std::vector<std::string> entities;
  if (!camera_entries::parse_map(entity + 4, zoom, entities)) return false;
  spec.zoom = static_cast<uint8_t>(zoom);
  for (const std::string& name : entities) {
    if (spec.count >= kMaxEntities || name.size() >= kEntityChars) return false;
    snprintf(spec.entities[spec.count++], kEntityChars, "%s", name.c_str());
  }
  return spec.count > 0;
}

Drawn render(const Spec& spec, uint16_t* pixels, uint16_t w, uint16_t h, uint16_t stride) {
  if (!pixels || !w || !h || stride < w) return kNothing;
  const Canvas canvas = {pixels, w, h, stride};
  map_service::Position positions[kMaxEntities];
  double min_x = 0, max_x = 0, min_y = 0, max_y = 0;
  int known = 0;
  for (uint8_t i = 0; i < spec.count; ++i) {
    if (!map_service::position(spec.entities[i], positions[i])) continue;
    const double x = worldX(positions[i].lon), y = worldY(positions[i].lat);
    if (!known || x < min_x) min_x = x;
    if (!known || x > max_x) max_x = x;
    if (!known || y < min_y) min_y = y;
    if (!known || y > max_y) max_y = y;
    ++known;
  }
  if (!known) {
    for (uint16_t y = 0; y < h; ++y) {
      uint16_t* row = pixels + static_cast<size_t>(y) * stride;
      for (uint16_t x = 0; x < w; ++x) row[x] = kEmpty;
    }
    return kNothing;
  }

  // The closest zoom at which every position keeps a margin to the edge.
  int zoom = spec.zoom > map_service::kMaxZoom ? map_service::kMaxZoom : spec.zoom;
  const double room_x = w * 0.64, room_y = h * 0.64;
  while (zoom > kMinZoom && ((max_x - min_x) * (1 << zoom) > room_x || (max_y - min_y) * (1 << zoom) > room_y)) --zoom;
  const double scale = static_cast<double>(1UL << zoom);
  const int64_t left = static_cast<int64_t>(llround((min_x + max_x) / 2 * scale - w / 2.0));
  const int64_t top = static_cast<int64_t>(llround((min_y + max_y) / 2 * scale - h / 2.0));
  const int64_t world = static_cast<int64_t>(map_service::kTilePx) << zoom;

  bool complete = true;
  const int tile = map_service::kTilePx;
  for (int64_t ty = (top >= 0 ? top / tile : (top - tile + 1) / tile); ty * tile < top + h; ++ty) {
    for (int64_t tx = (left >= 0 ? left / tile : (left - tile + 1) / tile); tx * tile < left + w; ++tx) {
      // The part of this tile inside the picture.
      const int64_t x0 = tx * tile > left ? tx * tile : left;
      const int64_t y0 = ty * tile > top ? ty * tile : top;
      const int64_t x1 = (tx + 1) * tile < left + w ? (tx + 1) * tile : left + w;
      const int64_t y1 = (ty + 1) * tile < top + h ? (ty + 1) * tile : top + h;
      if (x1 <= x0 || y1 <= y0) continue;
      uint16_t* dst = pixels + static_cast<size_t>(y0 - top) * stride + (x0 - left);
      const int64_t wrapped = ((tx * tile % world) + world) % world / tile;
      const bool inside = ty >= 0 && ty * tile < world;
      const bool there = inside && map_service::copyTile(static_cast<uint8_t>(zoom), static_cast<uint32_t>(wrapped),
                                                         static_cast<uint32_t>(ty), dst, stride,
                                                         static_cast<uint16_t>(x0 - tx * tile),
                                                         static_cast<uint16_t>(y0 - ty * tile),
                                                         static_cast<uint16_t>(x1 - x0), static_cast<uint16_t>(y1 - y0));
      if (there) continue;
      if (inside) complete = false;
      for (int64_t y = y0; y < y1; ++y) {
        uint16_t* row = pixels + static_cast<size_t>(y - top) * stride;
        for (int64_t x = x0; x < x1; ++x) row[x - left] = kEmpty;
      }
    }
  }

  // Zones under the markers.
  const float marker = w < 200 ? 6.0f : 9.0f;
  for (uint8_t i = 0; i < spec.count; ++i) {
    const map_service::Position& position = positions[i];
    if (!position.known || position.radius_m <= 0) continue;
    const float cx = static_cast<float>(worldX(position.lon) * scale - left);
    const float cy = static_cast<float>(worldY(position.lat) * scale - top);
    const double metres_per_pixel = 156543.03392 * cos(position.lat * M_PI / 180.0) / scale;
    float radius = static_cast<float>(position.radius_m / metres_per_pixel);
    if (radius < marker) radius = marker;
    if (radius > 2000) continue;
    disc(canvas, cx, cy, radius, 0, kZone, 50);
    disc(canvas, cx, cy, radius, radius - 2, kZone, 230);
  }
  uint8_t tracker = 0;
  for (uint8_t i = 0; i < spec.count; ++i) {
    const map_service::Position& position = positions[i];
    if (position.radius_m > 0 || strncmp(spec.entities[i], "zone.", 5) == 0) continue;
    const uint16_t color = kMarkers[tracker++ % kMaxEntities];
    if (!position.known) continue;
    const float cx = static_cast<float>(worldX(position.lon) * scale - left);
    const float cy = static_cast<float>(worldY(position.lat) * scale - top);
    disc(canvas, cx, cy, marker + 3, 0, kInk, 70);
    disc(canvas, cx, cy, marker + 2, 0, kWhite, 255);
    disc(canvas, cx, cy, marker, 0, color, 255);
  }
  attribution(canvas);
  return complete ? kComplete : kPartly;
}

}  // namespace map_view

#endif
