// The entropy decoder below (Zig, Ipsf, huffext, bitext) is taken unchanged
// from TJpgDec R0.03 as LVGL 9.6 ships it, where those are private to
// tjpgd.c:
/*----------------------------------------------------------------------------/
/ TJpgDec - Tiny JPEG Decompressor R0.03                      (C)ChaN, 2021
/-----------------------------------------------------------------------------/
/ The TJpgDec is a generic JPEG decompressor module for tiny embedded systems.
/ This is a free software that opened for education, research and commercial
/  developments under license policy of following terms.
/
/  Copyright (C) 2021, ChaN, all right reserved.
/
/ * The TJpgDec module is a free software and there is NO WARRANTY.
/ * No restriction on use. You can use, modify and redistribute it for
/   personal, non-profit or commercial products UNDER YOUR RESPONSIBILITY.
/ * Redistributions of source code must retain the above copyright notice.
/----------------------------------------------------------------------------*/

#include "src/video/reduced_jpeg.h"

#if LV_USE_TJPGD

#include <string.h>

#if JD_FASTDECODE == 2
#define HUFF_BIT 10
#define HUFF_LEN (1 << HUFF_BIT)
#define HUFF_MASK (HUFF_LEN - 1)
#endif

namespace {

static const uint8_t Zig[64] = {    /* Zigzag-order to raster-order conversion table */
    0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static const uint16_t Ipsf[64] = {  /* See also aa_idct.png */
    (uint16_t)(1.00000 * 8192), (uint16_t)(1.38704 * 8192), (uint16_t)(1.30656 * 8192), (uint16_t)(1.17588 * 8192), (uint16_t)(1.00000 * 8192), (uint16_t)(0.78570 * 8192), (uint16_t)(0.54120 * 8192), (uint16_t)(0.27590 * 8192),
    (uint16_t)(1.38704 * 8192), (uint16_t)(1.92388 * 8192), (uint16_t)(1.81226 * 8192), (uint16_t)(1.63099 * 8192), (uint16_t)(1.38704 * 8192), (uint16_t)(1.08979 * 8192), (uint16_t)(0.75066 * 8192), (uint16_t)(0.38268 * 8192),
    (uint16_t)(1.30656 * 8192), (uint16_t)(1.81226 * 8192), (uint16_t)(1.70711 * 8192), (uint16_t)(1.53636 * 8192), (uint16_t)(1.30656 * 8192), (uint16_t)(1.02656 * 8192), (uint16_t)(0.70711 * 8192), (uint16_t)(0.36048 * 8192),
    (uint16_t)(1.17588 * 8192), (uint16_t)(1.63099 * 8192), (uint16_t)(1.53636 * 8192), (uint16_t)(1.38268 * 8192), (uint16_t)(1.17588 * 8192), (uint16_t)(0.92388 * 8192), (uint16_t)(0.63638 * 8192), (uint16_t)(0.32442 * 8192),
    (uint16_t)(1.00000 * 8192), (uint16_t)(1.38704 * 8192), (uint16_t)(1.30656 * 8192), (uint16_t)(1.17588 * 8192), (uint16_t)(1.00000 * 8192), (uint16_t)(0.78570 * 8192), (uint16_t)(0.54120 * 8192), (uint16_t)(0.27590 * 8192),
    (uint16_t)(0.78570 * 8192), (uint16_t)(1.08979 * 8192), (uint16_t)(1.02656 * 8192), (uint16_t)(0.92388 * 8192), (uint16_t)(0.78570 * 8192), (uint16_t)(0.61732 * 8192), (uint16_t)(0.42522 * 8192), (uint16_t)(0.21677 * 8192),
    (uint16_t)(0.54120 * 8192), (uint16_t)(0.75066 * 8192), (uint16_t)(0.70711 * 8192), (uint16_t)(0.63638 * 8192), (uint16_t)(0.54120 * 8192), (uint16_t)(0.42522 * 8192), (uint16_t)(0.29290 * 8192), (uint16_t)(0.14932 * 8192),
    (uint16_t)(0.27590 * 8192), (uint16_t)(0.38268 * 8192), (uint16_t)(0.36048 * 8192), (uint16_t)(0.32442 * 8192), (uint16_t)(0.27590 * 8192), (uint16_t)(0.21678 * 8192), (uint16_t)(0.14932 * 8192), (uint16_t)(0.07612 * 8192)
};

static int huffext(     /* >=0: decoded data, <0: error code */
    JDEC * jd,          /* Pointer to the decompressor object */
    unsigned int id,    /* Table ID (0:Y, 1:C) */
    unsigned int cls    /* Table class (0:DC, 1:AC) */
)
{
    size_t dc = jd->dctr;
    uint8_t * dp = jd->dptr;
    unsigned int d, flg = 0;

#if JD_FASTDECODE == 0
    uint8_t bm, nd, bl;
    const uint8_t * hb = jd->huffbits[id][cls]; /* Bit distribution table */
    const uint16_t * hc = jd->huffcode[id][cls]; /* Code word table */
    const uint8_t * hd = jd->huffdata[id][cls]; /* Data table */


    bm = jd->dbit;  /* Bit mask to extract */
    d = 0;
    bl = 16; /* Max code length */
    do {
        if(!bm) {       /* Next byte? */
            if(!dc) {   /* No input data is available, re-fill input buffer */
                dp = jd->inbuf; /* Top of input buffer */
                dc = jd->infunc(jd, dp, JD_SZBUF);
                if(!dc) return 0 - (int)JDR_INP;    /* Err: read error or wrong stream termination */
            }
            else {
                dp++;   /* Next data ptr */
            }
            dc--;       /* Decrement number of available bytes */
            if(flg) {       /* In flag sequence? */
                flg = 0;    /* Exit flag sequence */
                if(*dp != 0) return 0 - (int)JDR_FMT1;  /* Err: unexpected flag is detected (may be corrupted data) */
                *dp = 0xFF;             /* The flag is a data 0xFF */
            }
            else {
                if(*dp == 0xFF) {       /* Is start of flag sequence? */
                    flg = 1;
                    continue;  /* Enter flag sequence, get trailing byte */
                }
            }
            bm = 0x80;      /* Read from MSB */
        }
        d <<= 1;            /* Get a bit */
        if(*dp & bm) d++;
        bm >>= 1;

        for(nd = *hb++; nd; nd--) {     /* Search the code word in this bit length */
            if(d == *hc++) {    /* Matched? */
                jd->dbit = bm;
                jd->dctr = dc;
                jd->dptr = dp;
                return *hd;     /* Return the decoded data */
            }
            hd++;
        }
        bl--;
    } while(bl);

#else
    const uint8_t * hb, * hd;
    const uint16_t * hc;
    unsigned int nc, bl, wbit = jd->dbit % 32;
    uint32_t w = jd->wreg & ((1UL << wbit) - 1);


    while(wbit < 16) {  /* Prepare 16 bits into the working register */
        if(jd->marker) {
            d = 0xFF;   /* Input stream has stalled for a marker. Generate stuff bits */
        }
        else {
            if(!dc) {   /* Buffer empty, re-fill input buffer */
                dp = jd->inbuf;                     /* Top of input buffer */
                dc = jd->infunc(jd, dp, JD_SZBUF);
                if(!dc) return 0 - (int)JDR_INP;    /* Err: read error or wrong stream termination */
            }
            d = *dp++;
            dc--;
            if(flg) {       /* In flag sequence? */
                flg = 0;    /* Exit flag sequence */
                if(d != 0) jd->marker = d;  /* Not an escape of 0xFF but a marker */
                d = 0xFF;
            }
            else {
                if(d == 0xFF) {         /* Is start of flag sequence? */
                    flg = 1;
                    continue;  /* Enter flag sequence, get trailing byte */
                }
            }
        }
        w = w << 8 | d; /* Shift 8 bits in the working register */
        wbit += 8;
    }
    jd->dctr = dc;
    jd->dptr = dp;
    jd->wreg = w;

#if JD_FASTDECODE == 2
    /* Table search for the short codes */
    d = (unsigned int)(w >> (wbit - HUFF_BIT)); /* Short code as table index */
    if(cls) {   /* AC element */
        d = jd->hufflut_ac[id][d];  /* Table decode */
        if(d != 0xFFFF) {   /* It is done if hit in short code */
            jd->dbit = wbit - (d >> 8); /* Snip the code length */
            return d & 0xFF;    /* b7..0: zero run and following data bits */
        }
    }
    else {      /* DC element */
        d = jd->hufflut_dc[id][d];  /* Table decode */
        if(d != 0xFF) {     /* It is done if hit in short code */
            jd->dbit = wbit - (d >> 4); /* Snip the code length  */
            return d & 0xF; /* b3..0: following data bits */
        }
    }

    /* Incremental search for the codes longer than HUFF_BIT */
    hb = jd->huffbits[id][cls] + HUFF_BIT;              /* Bit distribution table */
    hc = jd->huffcode[id][cls] + jd->longofs[id][cls];  /* Code word table */
    hd = jd->huffdata[id][cls] + jd->longofs[id][cls];  /* Data table */
    bl = HUFF_BIT + 1;
#else
    /* Incremental search for all codes */
    hb = jd->huffbits[id][cls]; /* Bit distribution table */
    hc = jd->huffcode[id][cls]; /* Code word table */
    hd = jd->huffdata[id][cls]; /* Data table */
    bl = 1;
#endif
    for(; bl <= 16; bl++) {     /* Incremental search */
        nc = *hb++;
        if(nc) {
            d = w >> (wbit - bl);
            do {    /* Search the code word in this bit length */
                if(d == *hc++) {        /* Matched? */
                    jd->dbit = wbit - bl;   /* Snip the huffman code */
                    return *hd;         /* Return the decoded data */
                }
                hd++;
            } while(--nc);
        }
    }
#endif

    return 0 - (int)JDR_FMT1;   /* Err: code not found (may be corrupted data) */
}

static int bitext(  /* >=0: extracted data, <0: error code */
    JDEC * jd,          /* Pointer to the decompressor object */
    unsigned int nbit   /* Number of bits to extract (1 to 16) */
)
{
    size_t dc = jd->dctr;
    uint8_t * dp = jd->dptr;
    unsigned int d, flg = 0;

#if JD_FASTDECODE == 0
    uint8_t mbit = jd->dbit;

    d = 0;
    do {
        if(!mbit) {             /* Next byte? */
            if(!dc) {           /* No input data is available, re-fill input buffer */
                dp = jd->inbuf; /* Top of input buffer */
                dc = jd->infunc(jd, dp, JD_SZBUF);
                if(!dc) return 0 - (int)JDR_INP;    /* Err: read error or wrong stream termination */
            }
            else {
                dp++;           /* Next data ptr */
            }
            dc--;               /* Decrement number of available bytes */
            if(flg) {           /* In flag sequence? */
                flg = 0;        /* Exit flag sequence */
                if(*dp != 0) return 0 - (int)JDR_FMT1;  /* Err: unexpected flag is detected (may be corrupted data) */
                *dp = 0xFF;     /* The flag is a data 0xFF */
            }
            else {
                if(*dp == 0xFF) {       /* Is start of flag sequence? */
                    flg = 1;
                    continue;  /* Enter flag sequence */
                }
            }
            mbit = 0x80;        /* Read from MSB */
        }
        d <<= 1;    /* Get a bit */
        if(*dp & mbit) d |= 1;
        mbit >>= 1;
        nbit--;
    } while(nbit);

    jd->dbit = mbit;
    jd->dctr = dc;
    jd->dptr = dp;
    return (int)d;

#else
    unsigned int wbit = jd->dbit % 32;
    uint32_t w = jd->wreg & ((1UL << wbit) - 1);


    while(wbit < nbit) {    /* Prepare nbit bits into the working register */
        if(jd->marker) {
            d = 0xFF;   /* Input stream stalled, generate stuff bits */
        }
        else {
            if(!dc) {   /* Buffer empty, re-fill input buffer */
                dp = jd->inbuf; /* Top of input buffer */
                dc = jd->infunc(jd, dp, JD_SZBUF);
                if(!dc) return 0 - (int)JDR_INP;    /* Err: read error or wrong stream termination */
            }
            d = *dp++;
            dc--;
            if(flg) {       /* In flag sequence? */
                flg = 0;    /* Exit flag sequence */
                if(d != 0) jd->marker = d;  /* Not an escape of 0xFF but a marker */
                d = 0xFF;
            }
            else {
                if(d == 0xFF) {         /* Is start of flag sequence? */
                    flg = 1;
                    continue;  /* Enter flag sequence, get trailing byte */
                }
            }
        }
        w = w << 8 | d; /* Get 8 bits into the working register */
        wbit += 8;
    }
    jd->wreg = w;
    jd->dbit = wbit - nbit;
    jd->dctr = dc;
    jd->dptr = dp;

    return (int)(w >> ((wbit - nbit) % 32));
#endif
}

inline uint8_t clip8(int value) { return value < 0 ? 0 : (value > 255 ? 255 : static_cast<uint8_t>(value)); }

// Q12 factors of the 4 point inverse transform.
constexpr int32_t kC0 = 2896;  // cos(pi/4)
constexpr int32_t kC1 = 3784;  // cos(pi/8)
constexpr int32_t kC3 = 1567;  // cos(3 pi/8)

// One line of four values in place, `step` apart.
inline void idct4(int32_t* v, int step) {
  const int32_t e0 = v[0] * kC0 >> 12;
  const int32_t e2 = v[2 * step] * kC0 >> 12;
  const int32_t o0 = (v[step] * kC1 + v[3 * step] * kC3) >> 12;
  const int32_t o1 = (v[step] * kC3 - v[3 * step] * kC1) >> 12;
  v[0] = e0 + e2 + o0;
  v[step] = e0 - e2 + o1;
  v[2 * step] = e0 - e2 - o1;
  v[3 * step] = e0 + e2 - o0;
}

}  // namespace

namespace reduced_jpeg {

JRESULT decomp(JDEC* jd, int (*out)(JDEC*, void*, JRECT*), uint8_t shift) {
  if (!jd || !out || shift < 1 || shift > 3) return JDR_PAR;
  const unsigned n = 8U >> shift;  // samples per block and direction
  const unsigned out_w = jd->width >> shift;
  const unsigned out_h = jd->height >> shift;
  const unsigned nby = static_cast<unsigned>(jd->msx) * jd->msy;
  if (nby == 0 || nby > 4) return JDR_FMT3;
  // The plain quantizers of the lowest 4 x 4 coefficients (the decoder's
  // tables carry the full transform's scale factors).
  int32_t quantizer[4][16];
  for (unsigned t = 0; t < 4; ++t) {
    for (unsigned i = 0; i < 16; ++i) {
      const unsigned raster = (i >> 2) * 8U + (i & 3U);
      quantizer[t][i] = jd->qttbl[t] ? jd->qttbl[t][raster] / Ipsf[raster] : 0;
    }
  }
  int16_t samples[6][16];  // up to four Y blocks, Cb, Cr
  uint8_t pixels[16 * 16 * 3 / 4];  // the largest reduced block, 8 x 8
  const unsigned mcu_w = jd->msx * 8U;
  const unsigned mcu_h = jd->msy * 8U;
  const unsigned red_w = jd->msx * n;
  const unsigned red_h = jd->msy * n;
  jd->scale = 0;
  jd->dcv[2] = jd->dcv[1] = jd->dcv[0] = 0;
  uint16_t rst = 0, rsc = 0;

  for (unsigned y = 0; y < jd->height; y += mcu_h) {
    for (unsigned x = 0; x < jd->width; x += mcu_w) {
      if (jd->nrst && rst++ == jd->nrst) {
        const JRESULT rc = jd_restart(jd, rsc++);
        if (rc != JDR_OK) return rc;
        rst = 1;
      }
      for (unsigned blk = 0; blk < nby + 2; ++blk) {
        const unsigned cmp = blk < nby ? 0 : blk - nby + 1;
        int16_t* dst = samples[blk < nby ? blk : 4 + (cmp - 1)];
        if (cmp && jd->ncomp != 3) {
          for (unsigned i = 0; i < 16; ++i) dst[i] = 128;
          continue;
        }
        const unsigned id = cmp ? 1 : 0;
        const int32_t* q = quantizer[jd->qtid[cmp]];
        int32_t c[16];
        int d = huffext(jd, id, 0);
        if (d < 0) return static_cast<JRESULT>(0 - d);
        unsigned bc = static_cast<unsigned>(d);
        d = jd->dcv[cmp];
        if (bc) {
          int e = bitext(jd, bc);
          if (e < 0) return static_cast<JRESULT>(0 - e);
          bc = 1U << (bc - 1);
          if (!(e & bc)) e -= (bc << 1) - 1;
          d += e;
          jd->dcv[cmp] = static_cast<int16_t>(d);
        }
        memset(c, 0, sizeof(c));
        c[0] = d * q[0];
        bool any_ac = false;
        unsigned z = 1;
        do {
          d = huffext(jd, id, 1);
          if (d == 0) break;
          if (d < 0) return static_cast<JRESULT>(0 - d);
          bc = static_cast<unsigned>(d);
          z += bc >> 4;
          if (z >= 64) return JDR_FMT1;
          if (bc &= 0x0F) {
            d = bitext(jd, bc);
            if (d < 0) return static_cast<JRESULT>(0 - d);
            bc = 1U << (bc - 1);
            if (!(d & bc)) d -= (bc << 1) - 1;
            const unsigned raster = Zig[z];
            const unsigned u = raster & 7U;
            const unsigned v = raster >> 3;
            if (u < n && v < n) {
              c[v * 4 + u] = d * q[v * 4 + u];
              any_ac = true;
            }
          }
        } while (++z < 64);

        if (n == 1 || !any_ac) {
          const int16_t value = static_cast<int16_t>((c[0] >> 3) + 128);
          for (unsigned i = 0; i < 16; ++i) dst[i] = value;
        } else if (n == 2) {
          dst[0] = static_cast<int16_t>(((c[0] + c[1] + c[4] + c[5]) >> 3) + 128);
          dst[1] = static_cast<int16_t>(((c[0] - c[1] + c[4] - c[5]) >> 3) + 128);
          dst[4] = static_cast<int16_t>(((c[0] + c[1] - c[4] - c[5]) >> 3) + 128);
          dst[5] = static_cast<int16_t>(((c[0] - c[1] - c[4] + c[5]) >> 3) + 128);
        } else {
          for (unsigned i = 0; i < 4; ++i) idct4(c + i, 4);      // columns
          for (unsigned i = 0; i < 4; ++i) idct4(c + i * 4, 1);  // rows
          for (unsigned i = 0; i < 16; ++i) dst[i] = static_cast<int16_t>((c[i] >> 2) + 128);
        }
      }

      const unsigned left = x >> shift;
      const unsigned top = y >> shift;
      if (left >= out_w || top >= out_h) continue;
      const unsigned rx = left + red_w <= out_w ? red_w : out_w - left;
      const unsigned ry = top + red_h <= out_h ? red_h : out_h - top;
      uint8_t* pix = pixels;
      for (unsigned iy = 0; iy < ry; ++iy) {
        const unsigned block_row = (iy / n) * jd->msx;
        const unsigned sample_row = (iy % n) * 4U;
        const unsigned chroma_row = (iy / jd->msy) * 4U;
        for (unsigned ix = 0; ix < rx; ++ix) {
          const int yy = samples[block_row + ix / n][sample_row + ix % n];
          const unsigned chroma = chroma_row + ix / jd->msx;
          const int cb = samples[4][chroma] - 128;
          const int cr = samples[5][chroma] - 128;
          *pix++ = clip8(yy + ((1815 * cb) >> 10));
          *pix++ = clip8(yy - ((352 * cb + 731 * cr) >> 10));
          *pix++ = clip8(yy + ((1436 * cr) >> 10));
        }
      }
      JRECT rect;
      rect.left = static_cast<uint16_t>(left);
      rect.right = static_cast<uint16_t>(left + rx - 1);
      rect.top = static_cast<uint16_t>(top);
      rect.bottom = static_cast<uint16_t>(top + ry - 1);
      if (!out(jd, pixels, &rect)) return JDR_INTR;
    }
  }
  return JDR_OK;
}

}  // namespace reduced_jpeg

#endif  // LV_USE_TJPGD
