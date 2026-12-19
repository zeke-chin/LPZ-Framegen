/* ovl_tile.h - the display buffers' tile format, shared by g6-report (which converts the server's tiles into it), the
 * overlay module (its GPU self-test) and the host tests. Plain C99, header only, no PS5 dependency.
 *
 * Tiling (64KB_R_X, gtavi-ps5-native-subs src/ui/subs_tile.h, itself ps5-mvfg menu_draw.h): a display buffer is a
 * grid of 128 x 128-texel tiles, 64 KiB each, row major (30 x 17 at 3840 x 2176). Inside a tile the byte offset of
 * texel (x, y) is dx(x) ^ dy(y).
 *
 * Formats (subs_color.h):
 *   SDR  premultiplied RGBA8, R in the low byte (memory order R, G, B, A): the server's tile format as it is.
 *   HDR  packed 2:10:10:10 SMPTE ST 2084 (PQ) BT.2020 codes, R in bits 0-9, premultiplied in code space by an 8-bit
 *        alpha kept in a separate 16 KiB plane (same texel order); sRGB 1.0 maps to the paper white.
 * Blend (the GPU kernel subs_blend_*.ll, bit for bit): dst = layer + frame * (1 - alpha), opacity k 0..256.
 *
 * Derived from gtavi-ps5-native-subs (GPL-3.0-or-later). SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef G6_OVL_TILE_H
#define G6_OVL_TILE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#define OVL_TILE_DIM 128u
#define OVL_TILE_TEXELS (OVL_TILE_DIM * OVL_TILE_DIM) /* 16384 */
#define OVL_TILE_BYTES (OVL_TILE_TEXELS * 4u)        /* 65536 */
#define OVL_GRID_W 30u                                /* the 3840 x 2176 display buffer */
#define OVL_GRID_H 17u
#define OVL_PAPER_WHITE 203u                          /* cd/m2, ITU-R BT.2408 reference white */
#define OVL_HDR_MIN_WHITE 80u                         /* configurable subtitle white, cd/m2 */
#define OVL_HDR_MAX_WHITE 1000u                       /* the PQ table spans 0..this; whiter settings clamp */

/* One record per non-transparent tile. All offsets are bytes, relative to the start of the respective buffer. */
#define OVL_EQ_EMPTY (1u << 31)
#define OVL_EQ_EXTRA 4u  /* 42x34 can intersect at most four tiles */
#define OVL_JOB_SCALE 8u   /* only if MOVE is clear (otherwise bit 3 is part of the rate) */
#define OVL_IS_SCALE(f) (((f) & (OVL_JOB_SCALE | OVL_JOB_MOVE)) == OVL_JOB_SCALE)
#define OVL_SCALE_MAP 128u /* 16 rows x 8 columns, slot + 1, zero for transparent */
#define OVL_JOB_HDR 1u
#define OVL_JOB_MOVE 2u
#define OVL_JOB_SMOOTH 4u
typedef struct {
    uint32_t dst_off;
    uint32_t k;              /* bits 0..8 opacity, 9..31 optional EQ geometry */
    uint32_t col_off;
    uint32_t alpha_off;      /* 0 for SDR */
    uint32_t flags;
    uint32_t start_ms;       /* MOVE: flags[3:15] Q19 rate, flags[16:31] two alpha bytes */
    uint32_t endpoints;      /* signed y0 | y1 << 16, dst_off is now the column offset */
    uint32_t clip;           /* top | bottom << 16, zero for ordinary static jobs */
} ovl_job;

static inline uint32_t ovl_dx(uint32_t i)
{
    return ((i << 2) & 0x0Cu) ^ ((i << 5) & 0x380u) ^ ((i << 4) & 0x400u) ^ ((i << 6) & 0x800u) ^ ((i << 9) & 0xA000u);
}
static inline uint32_t ovl_dy(uint32_t i)
{
    return ((i << 4) & 0x70u) ^ ((i << 5) & 0xF00u) ^ ((i << 9) & 0x1000u) ^ ((i << 8) & 0x4000u);
}

/* texel index inside a tile of (x, y), 0..127 each */
typedef struct { uint16_t dx[128], dy[128]; } ovl_swizzle;
static inline void ovl_swizzle_init(ovl_swizzle *s)
{
    for (uint32_t i = 0; i < 128u; i++)
        s->dx[i] = (uint16_t)(ovl_dx(i) >> 2), s->dy[i] = (uint16_t)(ovl_dy(i) >> 2);
}
static inline uint32_t ovl_texel(const ovl_swizzle *s, uint32_t x, uint32_t y)
{
    return (uint32_t)(s->dx[x & 127u] ^ s->dy[y & 127u]);
}

/* one linear 128 x 128 tile (row major) -> display texel order */
static inline void ovl_tile_sdr(const ovl_swizzle *s, const uint32_t *lin, uint32_t *out)
{
    for (uint32_t y = 0; y < 128u; y++)
        for (uint32_t x = 0; x < 128u; x++)
            out[ovl_texel(s, x, y)] = lin[y * 128u + x];
}

/* ---- HDR ---- */
typedef struct {
    float srgb_lin[256];
    uint16_t pq[4096]; /* index round(sqrt(L) * 4095), L linear BT.2020 relative to OVL_HDR_MAX_WHITE */
    float gain;        /* subtitle white / OVL_HDR_MAX_WHITE: changes brightness at run time without pow() */
} ovl_lut;

static inline double ovl_pq_encode(double nits)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                 c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double y = nits <= 0.0 ? 0.0 : nits >= 10000.0 ? 1.0 : nits / 10000.0;
    const double yp = pow(y, m1);
    return pow((c1 + c2 * yp) / (1.0 + c3 * yp), m2);
}

static inline void ovl_lut_white(ovl_lut *l, uint32_t paper_white)
{
    if (paper_white < OVL_HDR_MIN_WHITE) paper_white = OVL_HDR_MIN_WHITE;
    if (paper_white > OVL_HDR_MAX_WHITE) paper_white = OVL_HDR_MAX_WHITE;
    l->gain = (float)paper_white / (float)OVL_HDR_MAX_WHITE;
}

static inline void ovl_lut_build(ovl_lut *l, uint32_t paper_white)
{
    for (int c = 0; c < 256; c++) {
        const double v = c / 255.0;
        l->srgb_lin[c] = (float)(v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4));
    }
    for (int i = 0; i < 4096; i++) {
        const double s = i / 4095.0;
        l->pq[i] = (uint16_t)floor(ovl_pq_encode(s * s * (double)OVL_HDR_MAX_WHITE) * 1023.0 + 0.5);
    }
    ovl_lut_white(l, paper_white);
}

/* one premultiplied RGBA8 texel -> the packed PQ texel (premultiplied) and its alpha (subs_color.cpp pack_hdr with
 * the 8-bit input widened to 16 bits) */
static inline uint32_t ovl_pack_hdr(const ovl_lut *l, uint32_t px, uint8_t *a8)
{
    const uint32_t a = px >> 24;
    *a8 = (uint8_t)a;
    if (!a)
        return 0;
    const float inv = 255.f / (float)(a * 257u);
    float lin[3];
    for (int k = 0; k < 3; k++) {
        const int code = (int)((float)(((px >> (8 * k)) & 0xFFu) * 257u) * inv + 0.5f);
        lin[k] = l->srgb_lin[code < 0 ? 0 : code > 255 ? 255 : code];
    }
    const float m[3] = {0.6274039f * lin[0] + 0.3292830f * lin[1] + 0.0433131f * lin[2],
                        0.0690973f * lin[0] + 0.9195404f * lin[1] + 0.0113623f * lin[2],
                        0.0163914f * lin[0] + 0.0880133f * lin[1] + 0.8955953f * lin[2]};
    uint32_t pq[3];
    for (int k = 0; k < 3; k++) {
        const float g = (m[k] >= 1.f ? 1.f : m[k]) * l->gain;
        const float v = g <= 0.f ? 0.f : g >= 1.f ? 1.f : g;
        const int i = (int)(sqrtf(v) * 4095.f + 0.5f);
        pq[k] = ((uint32_t)l->pq[i > 4095 ? 4095 : i] * a + 127u) / 255u;
    }
    return pq[0] | (pq[1] << 10) | (pq[2] << 20);
}

static inline void ovl_tile_hdr(const ovl_swizzle *s, const ovl_lut *l, const uint32_t *lin, uint32_t *out,
                                uint8_t *alpha)
{
    for (uint32_t y = 0; y < 128u; y++)
        for (uint32_t x = 0; x < 128u; x++) {
            const uint32_t t = ovl_texel(s, x, y);
            out[t] = ovl_pack_hdr(l, lin[y * 128u + x], &alpha[t]);
        }
}

/* ---- reference blend (subs_tile.cpp blend_tile_*_scalar): the GPU self-test's expected result ---- */
static inline void ovl_blend_sdr(uint32_t *dst, const uint32_t *src, const uint32_t *layer, uint32_t k)
{
    for (uint32_t i = 0; i < OVL_TILE_TEXELS; i++) {
        uint32_t s = layer[i];
        const uint32_t d = src[i];
        if (!s) {
            dst[i] = d;
            continue;
        }
        if (k != 256u) {
            uint32_t t = 0;
            for (uint32_t sh = 0; sh < 32u; sh += 8u)
                t |= ((((s >> sh) & 0xFFu) * k) >> 8) << sh;
            s = t;
        }
        const uint32_t a = s >> 24, ia = 256u - a - (a >> 7);
        uint32_t out = 0;
        for (uint32_t sh = 0; sh < 32u; sh += 8u) {
            const uint32_t c = ((((d >> sh) & 0xFFu) * ia) >> 8) + ((s >> sh) & 0xFFu);
            out |= (c > 255u ? 255u : c) << sh;
        }
        dst[i] = out;
    }
}

static inline void ovl_blend_hdr(uint32_t *dst, const uint32_t *src, const uint32_t *layer, const uint8_t *alpha,
                                 uint32_t k)
{
    for (uint32_t i = 0; i < OVL_TILE_TEXELS; i++) {
        const uint32_t d = src[i];
        uint32_t a = alpha[i];
        if (!a) {
            dst[i] = d;
            continue;
        }
        const uint32_t s = layer[i];
        if (k != 256u)
            a = (a * k) >> 8;
        const uint32_t ia = 256u - a - (a >> 7);
        uint32_t out = d & 0xC0000000u;
        for (uint32_t sh = 0; sh < 30u; sh += 10u) {
            uint32_t sc = (s >> sh) & 0x3FFu;
            if (k != 256u)
                sc = (sc * k) >> 8;
            const uint32_t c = ((((d >> sh) & 0x3FFu) * ia) >> 8) + sc;
            out |= (c > 1023u ? 1023u : c) << sh;
        }
        dst[i] = out;
    }
}

#endif
