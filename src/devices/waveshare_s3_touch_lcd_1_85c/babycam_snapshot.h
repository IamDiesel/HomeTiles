#pragma once

// A still of the BabyCam app's camera for a Camera tile that shows its
// picture (user 2026-12-13: "alle x Sekunden ein Bild anstatt des Icons"):
// one frame fetched like the stream's (babycam_fetch.h), decoded at a reduced
// size (video/reduced_jpeg.h) and scaled to the tile in a task of its own.
// One picture at a time, of the camera babycam_talk knows.

#include <cstdint>

namespace babycam_snapshot {

// Starts a w x h picture (fit: bridge_images::Fit, 0 fill / 1 whole picture /
// 2 as it is). False while one is being made or waits to be taken. Loop task.
bool request(uint16_t width, uint16_t height, uint8_t fit);

// The finished picture of exactly this request: native RGB565, w x h, from
// malloc (the caller frees it); nullptr while there is none. A failed one is
// dropped here.
uint16_t* take(uint16_t width, uint16_t height, uint8_t fit);

}  // namespace babycam_snapshot
