#pragma once

// JPEG decoding at 1/2, 1/4 or 1/8 of the picture's size for the software
// camera path (a direct camera's 1280 x 720 frames on a 320 pixel popup).
// Each 8 x 8 block is rebuilt from its lowest 4 x 4, 2 x 2 or 1 coefficients
// only, so the inverse transform, the color conversion and the output run
// over the reduced picture; the full decode with a 4 x 4 average afterwards
// took 0.58 s for one 1280 x 720 frame (2026-12-13, user: "direkt per cosine
// transform herunterrechnen").

#include <lvgl.h>

#include <libs/tjpgd/tjpgd.h>

namespace reduced_jpeg {

// Decodes a decoder that jd_prepare() filled. `shift` is 1 to 3. `out` gets
// each block row by row in B, G, R bytes like jd_decomp()'s, its rectangle
// in the reduced picture ((width >> shift) x (height >> shift)).
JRESULT decomp(JDEC* decoder, int (*out)(JDEC*, void*, JRECT*), uint8_t shift);

}  // namespace reduced_jpeg
