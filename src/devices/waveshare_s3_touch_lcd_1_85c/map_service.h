#pragma once

// What a map picture is made of (map_view.h): OpenStreetMap raster tiles and
// the positions of Home Assistant entities. One worker task with a stack in
// internal RAM loads tiles (flash first, then HTTPS) and asks Home Assistant
// for the positions (ha_api.h) while something shows a map; it decodes the
// tiles too (png565.h) and ends by itself.
//
// position(), copyTile() and version() only touch RAM: any task may call
// them, the camera task too.

#include <cstddef>
#include <cstdint>

namespace map_service {

constexpr uint16_t kTilePx = 256;
constexpr uint8_t kMaxZoom = 19;

struct Position {
  bool known = false;
  double lat = 0;
  double lon = 0;
  float radius_m = 0;  // a zone's
};

// The entity's last position; asking keeps it being fetched.
bool position(const char* entity, Position& out);
// Copies w x h pixels at (sx, sy) of tile z/x/y to dst (native RGB565,
// `stride` pixels per row). False while the tile is not there; it is then
// loaded.
bool copyTile(uint8_t z, uint32_t x, uint32_t y, uint16_t* dst, uint16_t stride, uint16_t sx, uint16_t sy,
              uint16_t w, uint16_t h);
// Goes up with every new tile and every changed position.
uint32_t version();
// Loop task: frees the pixels of tiles nobody showed for a while.
void service();
// Debug: a position without Home Assistant (stays until restart).
void inject(const char* entity, double lat, double lon, float radius_m);
// Debug: the state as JSON.
void describe(char* out, size_t out_size);

}  // namespace map_service
