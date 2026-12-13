#pragma once

// One picture of a BabyCam app's camera (after the user's interface notes and
// Lela OS VideoLogic.cpp). The camera pads every frame of its MJPEG stream to
// a block of 81920 bytes, and this chip's TCP window of 5760 bytes takes
// 350 ms for one (2026-12-13: 1.5 frames a second at best). So each frame is
// its own request: the stream is opened, read up to the JPEG's end marker and
// reset; the padding never crosses the air (user 2026-12-13: "kann man das
// Fenster nicht droppen?"). A running camera answers a new request at once.

#include <cstddef>
#include <cstdint>

namespace babycam_fetch {

// The JPEG's length in `out` (at most `capacity`), 0 on failure or when
// *stop became true. `host` is the camera's IPv4 address.
size_t frame(const char* host, uint16_t port, const char* client_uuid, uint8_t quality, uint8_t* out,
             size_t capacity, uint32_t stall_ms, const volatile bool* stop);

}  // namespace babycam_fetch
