#pragma once

// A small PNG decoder for map tiles: non-interlaced, 8 bits a channel (gray,
// RGB, palette, with or without alpha) or a palette or gray of 1, 2 or 4
// bits, straight to RGB565. It inflates with the ROM's tinfl and takes its
// memory from PSRAM, so any task may run it (LVGL's lodepng allocates from
// LVGL's heap: loop task only, and it failed there once the heap was in use).

#include <cstddef>
#include <cstdint>

namespace png565 {

// Decodes `png` (changed while decoding) into width x height pixels at `out`.
// False when it is no such PNG or has another size.
bool decode(uint8_t* png, size_t bytes, uint16_t* out, unsigned width, unsigned height);

}  // namespace png565
