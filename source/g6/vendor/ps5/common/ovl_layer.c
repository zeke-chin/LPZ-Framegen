/* SPDX-License-Identifier: GPL-3.0-only */
#include "ovl_layer.h"

_Static_assert(G6_TILE == OVL_TILE_DIM && G6_TILE_RAW == OVL_TILE_BYTES, "G6SP tile geometry");
_Static_assert(sizeof(ovl_job) == 32, "blend job size");

static int visible(const layer_tile *tile, uint32_t rows) {
    if (!tile) return 0;
    uint32_t n = tile->solid ? 1 : rows * OVL_TILE_DIM;
    for (uint32_t i = 0; i < n; i++)
        if (tile->px[i] >> 24) return 1;
    return 0;
}

static void pack_tile(const layer_tile *tile, uint32_t rows, const ovl_swizzle *sw, const ovl_lut *hdr,
                      uint32_t *colour, uint8_t *alpha) {
    if (tile->solid) {
        uint32_t px = tile->px[0];
        if (hdr) {
            uint8_t a;
            px = ovl_pack_hdr(hdr, px, &a);
            memset(alpha, a, OVL_TILE_TEXELS);
        }
        for (uint32_t i = 0; i < OVL_TILE_TEXELS; i++) colour[i] = px;
    } else if (hdr) {
        ovl_tile_hdr(sw, hdr, tile->px, colour, alpha);
    } else {
        ovl_tile_sdr(sw, tile->px, colour);
    }
    /* Never blend the padding below the last visible scanline, even for a SOLID tile. */
    for (uint32_t y = rows; y < OVL_TILE_DIM; y++)
        for (uint32_t x = 0; x < OVL_TILE_DIM; x++) {
            uint32_t t = ovl_texel(sw, x, y);
            colour[t] = 0;
            if (hdr) alpha[t] = 0;
        }
}

int ovl_pack_layer(const layer_pic *pic, const ovl_swizzle *sw, const ovl_lut *hdr,
                   uint32_t set_off, uint32_t capacity, ovl_job *jobs, uint32_t *set) {
    if (!pic) return -1;
    if (!pic->tile) return !pic->width && !pic->height ? 0 : -1;  /* disconnected */
    if (pic->width != OVL_GRID_W * OVL_TILE_DIM || pic->tiles_x != OVL_GRID_W ||
        !pic->height || pic->tiles_y > OVL_GRID_H || pic->tiles_y != (pic->height + OVL_TILE_DIM - 1) / OVL_TILE_DIM)
        return -1;
    if (!pic->opacity) return 0;

    /* Count before writing. A delta may retain many tiles from the previous picture. */
    uint16_t indices[OVL_GRID_W * OVL_GRID_H];
    uint32_t n = 0, total = OVL_GRID_W * pic->tiles_y;
    uint32_t last_rows = pic->height - (pic->tiles_y - 1u) * OVL_TILE_DIM;
    for (uint32_t i = 0; i < total; i++) {
        if (!visible(pic->tile[i], i < total - OVL_GRID_W ? OVL_TILE_DIM : last_rows)) continue;
        if (n == capacity) return -1;
        indices[n++] = (uint16_t)i;
    }
    if (!n) return 0;
    uint64_t bytes = (uint64_t)capacity * (OVL_TILE_BYTES + (hdr ? OVL_TILE_TEXELS : 0));
    if (!sw || !jobs || !set || set_off + bytes > (1ull << 32)) return -1;
    uint32_t k = (uint32_t)pic->opacity * 256u / 255u;
    for (uint32_t j = 0; j < n; j++) {
        uint32_t i = indices[j], colour = j * OVL_TILE_BYTES;
        uint32_t alpha = capacity * OVL_TILE_BYTES + j * OVL_TILE_TEXELS;
        jobs[j] = (ovl_job){.dst_off = i * OVL_TILE_BYTES, .k = k, .col_off = set_off + colour,
                            .alpha_off = hdr ? set_off + alpha : 0, .flags = hdr ? OVL_JOB_HDR : 0};
        pack_tile(pic->tile[i], i < total - OVL_GRID_W ? OVL_TILE_DIM : last_rows, sw, hdr,
                  set + j * OVL_TILE_TEXELS, hdr ? (uint8_t *)set + alpha : NULL);
    }
    return (int)n;
}
