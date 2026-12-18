// SPDX-License-Identifier: GPL-3.0-only
// One outstanding POST. Both frame indices can hold a different old picture.
// A new publication is allowed only after the previous one was latched, even
// when its ACK timed out. Pixel and table uploads share LPZ's staging buffer.
#pragma once
#include "client.h"
typedef struct {
    unsigned serial, token, step, bank;
    uint64_t started;
    int pending;
#ifdef G6_EMBEDDED
    unsigned backing[G6_BANKS], pixel_bank, set_id, last_pixels, animated;
    int staged;
#endif
} g6_pump;

static inline unsigned g6_free_bank(const unsigned done[2]) {
    for (unsigned b = 0; b < G6_BANKS; ++b)
        if ((!done[0] || b != (done[0] & 3)) && (!done[1] || b != (done[1] & 3))) return b;
    return G6_BANKS;
}
static inline void g6_jobs(ovl_job *table, const g6_header *h, unsigned b, int hdr) {
    for (unsigned j = 0; j < h->count; ++j) {
        unsigned off = g6_pixels(b);
        table[j] = (ovl_job){.dst_off = h->index[j] * OVL_TILE_BYTES, .k = h->opacity,
            .col_off = off + j * OVL_TILE_BYTES,
            .alpha_off = hdr ? off + G6_CAPACITY * OVL_TILE_BYTES + j * OVL_TILE_TEXELS : 0,
            .flags = hdr ? OVL_JOB_HDR : 0};
    }
}
static inline int g6_seen(unsigned token, const unsigned done[2]) {
    return !token || done[0] == token || done[1] == token;
}
static inline unsigned g6_next_token(g6_pump *p, unsigned count, const unsigned done[2]) {
    unsigned token;
    do { token = ((++p->serial & 0xffffffu) << 8) | (count << 2) | p->bank; }
    while (!token || g6_seen(token, done));
    return token;
}
#ifdef G6_EMBEDDED
static inline unsigned g6_free_pixels(const g6_pump *p, const unsigned done[2]) {
    for (unsigned i = 0; i < G6_BANKS; ++i) {
        unsigned a = done[0] & 3, b = done[1] & 3;
        if (done[0] && a < G6_BANKS && p->backing[a] == i) continue;
        if (done[1] && b < G6_BANKS && p->backing[b] == i) continue;
        return i;
    }
    return G6_BANKS;
}
#endif
