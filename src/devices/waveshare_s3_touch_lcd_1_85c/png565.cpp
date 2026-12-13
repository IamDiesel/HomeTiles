#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/png565.h"

#include <cstdlib>
#include <cstring>

#include <esp_heap_caps.h>
#include <miniz.h>

namespace png565 {
namespace {

inline uint32_t be32(const uint8_t* at) {
  return (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
         (static_cast<uint32_t>(at[2]) << 8) | at[3];
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

inline uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
  const int p = static_cast<int>(a) + b - c;
  const int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

}  // namespace

bool decode(uint8_t* png, size_t bytes, uint16_t* out, unsigned width, unsigned height) {
  static const uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (!png || !out || bytes < 8 + 25 || memcmp(png, kSignature, 8) != 0) return false;
  uint8_t depth = 0, type = 0;
  uint8_t palette[256 * 3] = {};
  size_t colors = 0;
  size_t packed = 0;  // the IDAT chunks' data, moved to the buffer's start
  bool header = false, ended = false;
  for (size_t at = 8; at + 12 <= bytes && !ended;) {
    const uint32_t length = be32(png + at);
    const uint8_t* name = png + at + 4;
    const uint8_t* data = png + at + 8;
    if (length > bytes || at + 12 + length > bytes) return false;
    if (memcmp(name, "IHDR", 4) == 0 && length >= 13) {
      if (be32(data) != width || be32(data + 4) != height || data[12] != 0) return false;
      depth = data[8];
      type = data[9];
      header = true;
    } else if (memcmp(name, "PLTE", 4) == 0) {
      colors = length / 3 > 256 ? 256 : length / 3;
      memcpy(palette, data, colors * 3);
    } else if (memcmp(name, "IDAT", 4) == 0) {
      if (!header) return false;
      memmove(png + packed, data, length);  // always at or before its own place
      packed += length;
    } else if (memcmp(name, "IEND", 4) == 0) {
      ended = true;
    }
    at += 12 + length;
  }
  if (!header || !packed) return false;
  unsigned channels = 0;
  switch (type) {
    case 0: channels = 1; break;  // gray
    case 2: channels = 3; break;  // RGB
    case 3: channels = 1; break;  // palette
    case 4: channels = 2; break;  // gray, alpha
    case 6: channels = 4; break;  // RGB, alpha
    default: return false;
  }
  const bool small = depth == 1 || depth == 2 || depth == 4;
  if (depth != 8 && !(small && (type == 0 || type == 3))) return false;
  const size_t row_bytes = (static_cast<size_t>(width) * channels * depth + 7) / 8;
  const size_t raw_bytes = (row_bytes + 1) * height;
  const size_t step = depth == 8 ? channels : 1;  // bytes a pixel, for the filters

  uint8_t* raw = static_cast<uint8_t*>(heap_caps_malloc(raw_bytes, MALLOC_CAP_SPIRAM));
  tinfl_decompressor* inflater =
      static_cast<tinfl_decompressor*>(heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM));
  bool ok = false;
  if (raw && inflater) {
    tinfl_init(inflater);
    size_t in_bytes = packed, out_bytes = raw_bytes;
    const tinfl_status status =
        tinfl_decompress(inflater, png, &in_bytes, raw, raw, &out_bytes,
                         TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    ok = status == TINFL_STATUS_DONE && out_bytes == raw_bytes;
  }
  free(inflater);
  for (unsigned y = 0; ok && y < height; ++y) {
    uint8_t* row = raw + static_cast<size_t>(y) * (row_bytes + 1);
    const uint8_t filter = row[0];
    uint8_t* line = row + 1;
    const uint8_t* above = y ? line - (row_bytes + 1) : nullptr;
    for (size_t i = 0; i < row_bytes; ++i) {
      const uint8_t a = i >= step ? line[i - step] : 0;
      const uint8_t b = above ? above[i] : 0;
      const uint8_t c = above && i >= step ? above[i - step] : 0;
      switch (filter) {
        case 0: break;
        case 1: line[i] = static_cast<uint8_t>(line[i] + a); break;
        case 2: line[i] = static_cast<uint8_t>(line[i] + b); break;
        case 3: line[i] = static_cast<uint8_t>(line[i] + ((static_cast<unsigned>(a) + b) >> 1)); break;
        case 4: line[i] = static_cast<uint8_t>(line[i] + paeth(a, b, c)); break;
        default: ok = false; break;
      }
    }
    uint16_t* pixels = out + static_cast<size_t>(y) * width;
    for (unsigned x = 0; ok && x < width; ++x) {
      unsigned value = 0;
      if (depth == 8) {
        value = line[static_cast<size_t>(x) * channels];
      } else {
        const unsigned bit = x * depth;
        value = (line[bit >> 3] >> (8 - depth - (bit & 7))) & ((1U << depth) - 1U);
      }
      if (type == 3) {
        const uint8_t* color = palette + (value < colors ? value : 0) * 3;
        pixels[x] = rgb565(color[0], color[1], color[2]);
      } else if (type == 2 || type == 6) {
        const uint8_t* color = line + static_cast<size_t>(x) * channels;
        pixels[x] = rgb565(color[0], color[1], color[2]);
      } else {
        const uint8_t gray = depth == 8 ? static_cast<uint8_t>(value)
                                        : static_cast<uint8_t>(value * 255U / ((1U << depth) - 1U));
        pixels[x] = rgb565(gray, gray, gray);
      }
    }
  }
  free(raw);
  return ok;
}

}  // namespace png565

#endif
