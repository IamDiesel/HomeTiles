#pragma once

// Video straight to the round panel, past LVGL, the frame shadow and the 5:3
// scaler (user 2026-12-13: the enlarged full screen cost the frame rate and
// the sound through them): a frame is scaled to all 360x360 panel pixels
// while it is sent. Loop task only (the panel's one writer).

#include <cstdint>

namespace panel_video {

// Shows `pixels` (native RGB565, `width` x `height`, `stride` pixels a row)
// on the whole panel. From the first frame on LVGL's own output is kept in
// the shadow only.
void frame(const uint16_t* pixels, int width, int height, int stride);

// Back to LVGL's picture; nothing without a frame before.
void end();

}  // namespace panel_video
