#pragma once

// A map picture (user 2026-12-13, like Lela OS's map widget, much smaller):
// OpenStreetMap tiles with a marker for every entity that has a position and
// a circle for a zone, fitted around them. Its source is a Camera tile entry
// of kind "m" (camera_entries.h); the entity id "map.z<zoom>,<entity>,..."
// carries everything.
//
// render() only reads RAM (map_service.h): any task may call it.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace map_view {

constexpr size_t kMaxEntities = 4;
constexpr size_t kEntityChars = 72;

struct Spec {
  uint8_t zoom = 16;  // the closest view; several positions zoom out to fit
  uint8_t count = 0;
  char entities[kMaxEntities][kEntityChars] = {};
};

inline bool is_map(const char* entity) { return entity && strncmp(entity, "map.", 4) == 0; }

// The spec in an entity id "map.z<zoom>,<entity>[,<entity>...]".
bool parse(const char* entity, Spec& spec);

enum Drawn : uint8_t { kNothing = 0, kPartly = 1, kComplete = 2 };

// Draws the map into w x h pixels (native RGB565, `stride` pixels per row):
// kNothing without any position (an empty picture), kPartly while tiles are
// missing, kComplete with all of it. What is missing is asked for;
// map_service::version() goes up when it arrives.
//
// With `controls` (the popup and full screen) the picture follows the view
// below and carries its buttons: an arrow at each edge and the zoom button.
Drawn render(const Spec& spec, uint16_t* pixels, uint16_t w, uint16_t h, uint16_t stride, bool controls = false);

// The view of the picture with controls (user 2026-12-13): three zoom steps,
// the fitted one first and two closer, and a shift by the arrows.
//
// A popup that opens starts from the fitted view again; the change between
// popup and full screen keeps the view.
void begin_view();
// A tap at (fx, fy), each 0..1 across the last picture with controls: true
// when it hit a button (the view changed), false when it is anyone's tap.
bool tap(float fx, float fy);
// Goes up with every change of the view.
uint32_t view_version();

}  // namespace map_view
