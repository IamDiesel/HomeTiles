#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_fetch.h"

#include <Arduino.h>
#include <lwip/sockets.h>

#include "src/video/tcp_ack_socket.h"

namespace babycam_fetch {
namespace {

// The offset behind the JPEG's end marker within data[0..bytes), 0 while it
// is not there yet. `scan` keeps the position between calls: the segments
// before the picture data are walked (a thumbnail's end marker in a header
// does not count), then the marker is searched.
struct JpegEndScan {
  size_t at = 2;
  bool in_data = false;
};

size_t jpegEnd(const uint8_t* data, size_t bytes, JpegEndScan& scan) {
  while (!scan.in_data) {
    if (scan.at + 4 > bytes) return 0;
    if (data[scan.at] != 0xFF) return SIZE_MAX;  // not a JPEG
    const uint8_t marker = data[scan.at + 1];
    const size_t length = (static_cast<size_t>(data[scan.at + 2]) << 8) | data[scan.at + 3];
    scan.at += 2 + length;
    if (marker == 0xDA) scan.in_data = true;
  }
  for (; scan.at + 1 < bytes; ++scan.at) {
    if (data[scan.at] == 0xFF && data[scan.at + 1] == 0xD9) return scan.at + 2;
  }
  return 0;
}

}  // namespace

size_t frame(const char* host, uint16_t port, const char* client_uuid, uint8_t quality, uint8_t* out,
             size_t capacity, uint32_t stall_ms, const volatile bool* stop) {
  tcp_ack::ConnectOptions options;
  options.log_prefix = "[BabyCam]";
  options.receive_buffer_bytes = 16 * 1024;
  options.connect_timeout_ms = 4000;
  options.poll_timeout_ms = 500;
  const int fd = tcp_ack::connectTo(host, port, options);
  if (fd < 0) return 0;
  // HTTP/1.0: the answer comes without chunked transfer coding.
  char request[320];
  const int request_bytes = snprintf(request, sizeof(request),
                                     "GET /api-stream/v1/video?id=hometiles&uuid=%s&quality=%u HTTP/1.0\r\n"
                                     "Host: %s:%u\r\nuuid: %s\r\nversionApp: 2.48\r\nConnection: close\r\n\r\n",
                                     client_uuid, static_cast<unsigned>(quality), host, static_cast<unsigned>(port),
                                     client_uuid);
  size_t jpeg_bytes = 0;
  bool sent = request_bytes > 0 && static_cast<size_t>(request_bytes) < sizeof(request);
  for (int done = 0; sent && done < request_bytes;) {
    const int wrote = send(fd, request + done, static_cast<size_t>(request_bytes - done), 0);
    if (wrote > 0) done += wrote;
    else if (!(wrote < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))) sent = false;
  }
  if (sent) {
    const uint32_t deadline = millis() + stall_ms;
    size_t filled = 0;
    bool started = false;  // the JPEG's first byte is at out[0]
    JpegEndScan scan;
    while (!(stop && *stop) && static_cast<int32_t>(millis() - deadline) < 0 && filled < capacity) {
      const int got = recv(fd, out + filled, capacity - filled, 0);
      if (got == 0) break;
      if (got < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        break;
      }
      filled += static_cast<size_t>(got);
      if (!started) {
        // Behind the answer's and the part's head lines.
        size_t start = SIZE_MAX;
        for (size_t i = 0; i + 2 < filled; ++i) {
          if (out[i] == 0xFF && out[i + 1] == 0xD8 && out[i + 2] == 0xFF) {
            start = i;
            break;
          }
        }
        if (start == SIZE_MAX) {
          if (filled > 2048) break;  // no picture behind the heads
          continue;
        }
        memmove(out, out + start, filled - start);
        filled -= start;
        started = true;
      }
      const size_t end = jpegEnd(out, filled, scan);
      if (end == SIZE_MAX) break;
      if (end) {
        jpeg_bytes = end;
        break;
      }
    }
  }
  // Reset instead of a close: the padding still on its way is not waited for.
  const struct linger reset = {1, 0};
  setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
  close(fd);
  return (stop && *stop) ? 0 : jpeg_bytes;
}

}  // namespace babycam_fetch

#endif
