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

static void motion(ovl_job *job, const g6_lyrics *a, uint32_t x, uint32_t y) {
    if (!a->duration_ms || x < a->x0 || x >= a->x1) return;
    uint32_t top = a->top, bottom = a->bottom, from = y * OVL_TILE_DIM, to = from;
    uint32_t k0 = 255, k1 = 255;
    if (y >= a->y0 && y < a->y1) {
        from += a->from_y;
        to += a->to_y;
        k0 = y >= a->old0 && y < a->old1 ? a->active : a->idle;
        k1 = y >= a->new0 && y < a->new1 ? a->active : a->idle;
        if (y < a->show0 || y >= a->show1) k0 = 0;
        if (y < a->next0 || y >= a->next1) k1 = 0;
    } else {
        /* Static metadata may share a tile with the viewport edge. Transparent writes
         * there would race the moving jobs, so only draw the portion outside. */
        if (from + OVL_TILE_DIM <= top || from >= bottom) return;
        if (from < top) bottom = top, top = 0;
        else top = bottom, bottom = 2160;
    }
    uint32_t rate = (524288u + a->duration_ms / 2u) / a->duration_ms;
    job->dst_off = x * OVL_TILE_BYTES;
    job->flags |= OVL_JOB_MOVE | (a->ease ? OVL_JOB_SMOOTH : 0) | (rate << 3) | (k0 << 16) | (k1 << 24);
    job->start_ms = (uint32_t)(a->start_us / 1000);
    job->endpoints = (from & 65535) | (to << 16);
    job->clip = top | (bottom << 16);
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
    if (!sw || !jobs || (!set && !pic->lyrics.base_set) || set_off + bytes > (1ull << 32)) return -1;
    uint32_t k = (uint32_t)pic->opacity * 256u / 255u;
    for (uint32_t j = 0; j < n; j++) {
        uint32_t i = indices[j], colour = j * OVL_TILE_BYTES;
        uint32_t alpha = capacity * OVL_TILE_BYTES + j * OVL_TILE_TEXELS;
        jobs[j] = (ovl_job){.dst_off = i * OVL_TILE_BYTES, .k = k, .col_off = set_off + colour,
                            .alpha_off = hdr ? set_off + alpha : 0, .flags = hdr ? OVL_JOB_HDR : 0};
        const g6_lyrics *a = &pic->lyrics;
        unsigned tx = i % OVL_GRID_W, ty = i / OVL_GRID_W;
        if (a->ease == G6_EASE_SIDE && tx >= a->x0 && tx < a->x1 && ty >= a->y0 && ty < a->y1)
            jobs[j].flags |= OVL_JOB_SCALE;
        else motion(&jobs[j], &pic->lyrics, i % OVL_GRID_W, i / OVL_GRID_W);
        if (set)
            pack_tile(pic->tile[i], i < total - OVL_GRID_W ? OVL_TILE_DIM : last_rows, sw, hdr,
                      set + j * OVL_TILE_TEXELS, hdr ? (uint8_t *)set + alpha : NULL);
    }
    return (int)n;
}

/* One owner per destination vector. Reuse static metadata jobs, including the clipped
 * row immediately above the lyric viewport. Empty tiles need a job but no pixel slot. */
unsigned ovl_equalizer_jobs(const layer_pic *pic, ovl_job *jobs, unsigned n, int hdr) {
    const g6_equalizer *e = &pic->eq;
    if (!e->width || !pic->opacity) return 0;
    unsigned extra = 0;
    for (unsigned ty = e->y / 128; ty <= (e->y + e->height - 1u) / 128; ++ty)
        for (unsigned tx = e->x / 128; tx <= (e->x + e->width - 1u) / 128; ++tx) {
            unsigned dst = (ty * OVL_GRID_W + tx) * OVL_TILE_BYTES;
            unsigned i = 0;
            for (; i < n; ++i) {
                ovl_job *j = &jobs[i];
                if (OVL_IS_SCALE(j->flags)) continue;
                if (j->clip ? j->dst_off == tx * OVL_TILE_BYTES && j->endpoints == ty * 128u * 65537u
                              && (e->y >= (j->clip & 65535u) && e->y + e->height <= (j->clip >> 16))
                            : j->dst_off == dst) break;
            }
            if (i == n) {
                i += extra++;
                jobs[i] = (ovl_job){.dst_off = dst, .k = OVL_EQ_EMPTY | (pic->opacity * 256u / 255u),
                                    .flags = hdr ? OVL_JOB_HDR : 0};
            }
            /* Upper bits of k: local origin biased by 64, design height, running, no backing pixels. */
            jobs[i].k |= ((e->x + 64u - tx * 128) << 9) | ((e->y + 64u - ty * 128) << 17)
                       | ((e->height / 2u) << 25) | ((unsigned)e->running << 30);
            jobs[i].start_ms = e->start_ms;
        }
    return extra;
}

/* The focus stays at full size. All earlier/later rows shrink about their common
 * aligned edge. Interpolating the two layouts preserves separation during a scroll. */
static int row_center(int lo, int hi, int first, int last, int dy) {
    if (lo == first) return (lo + hi) * 64 + dy;
    int above = hi <= first;
    int distance = above ? 2 * first - lo - hi : lo + hi - 2 * last;
    int gap = 16 + (distance * 64 * (above ? 60 : 66) + 50) / 100;
    return dy + (above ? first * 128 - gap : last * 128 + gap);
}

static unsigned role(unsigned row, unsigned first, unsigned last) {
    return row < first ? 0 : row >= last ? 2 : 1;
}

void ovl_scale_jobs(const layer_pic *pic, ovl_job *jobs, unsigned n, uint8_t map[OVL_SCALE_MAP]) {
    const g6_lyrics *a = &pic->lyrics;
    unsigned ends = a->geometry[1] | (a->geometry[2] << 8);
    unsigned right = a->x1 == 30, anchor = right ? 3840 - a->geometry[0] : a->geometry[0];
    memset(map, 0, OVL_SCALE_MAP);
    unsigned begin = a->y0, index = 0;
    for (unsigned end = begin + 1; end <= a->y1; ++end) {
        if (!(ends & (1u << (end - 1)))) continue;
        unsigned first = index, count = 0;
        /* The packer orders real slots by source row. Static content may be interleaved. */
        while (index < n) {
            ovl_job *j = &jobs[index];
            unsigned tile = j->dst_off / OVL_TILE_BYTES, y = tile / 30;
            if (OVL_IS_SCALE(j->flags)) {
                if (y >= end) break;
                map[y * 8 + ((tile % 30) & 7)] = (uint8_t)(index + 1);
                count++;
            }
            index++;
        }
        unsigned r0 = role(begin, a->old0, a->old1);
        unsigned r1 = role(begin, a->new0, a->new1);
        unsigned hidden0 = begin < a->show0 || begin >= a->show1;
        unsigned hidden1 = begin < a->next0 || begin >= a->next1;
        int y0 = row_center(begin, end, a->old0, a->old1, a->from_y);
        int y1 = row_center(begin, end, a->new0, a->new1, a->to_y);
        unsigned part = 0;
        for (unsigned i = first; i < index; i++) {
            ovl_job *j = &jobs[i];
            if (!OVL_IS_SCALE(j->flags)) continue;
            j->dst_off = (a->x1 - a->x0 - 1u) * OVL_TILE_BYTES;
            j->k |= (part++ << 9) | (count << 15) | ((unsigned)a->duration_ms << 21);
            j->flags |= (hidden0 << 2) | (hidden1 << 31);
            j->flags |= (r0 << 4) | (r1 << 6) | (anchor << 8) | (begin << 20) | (end << 25) | (right << 30);
            j->start_ms = (uint32_t)(a->start_us / 1000);
            j->endpoints = (uint16_t)y0 | ((uint32_t)y1 << 16);
            j->clip = a->top | ((uint32_t)a->bottom << 16);
        }
        begin = end;
    }
}
