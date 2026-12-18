// SPDX-License-Identifier: GPL-3.0-only
// Adapted from gta6-subs-ps5 f3a7e4a ps5/overlay/gpu_blend.cpp (GPL-3.0-or-later)
// and LPZ sub.c. Included after LPZ's sh() and barrier().
#pragma once
#include "layout.h"
#include "gtavi_blend_isa.h"

static uint64_t g6_base;
static uint64_t g6_history(int k) {
    return g6_base + G6_CLEAN + (uint64_t)k * G6_HISTORY_BYTES;
}
static uint32_t *g6_copy(uint32_t *w, uint64_t src, uint64_t dst, unsigned bytes) {
    while (bytes) {
        unsigned n = bytes > 0x100000 ? 0x100000 : bytes;
        w[0] = 0xc0055000u;
        w[1] = bytes == n ? 0xe0300000u : 0x60300000u;
        w[2] = src; w[3] = src >> 32;
        w[4] = dst; w[5] = dst >> 32; w[6] = n;
        w += 7; src += n; dst += n; bytes -= n;
    }
    return w;
}

enum g6_pass { G6_REAL, G6_PREDICTED, G6_MID };
static uint32_t *g6_draw(uint32_t *w, enum g6_pass pass, int k, uint64_t dst,
                         uint64_t ui, uint64_t mark, uint32_t val) {
    uint32_t latch = G6_LATCH + 4 * k;
    w = barrier(w, mark, val++);
    if (pass == G6_REAL) {
        // XRS must sample the original image even after the real flip.
        w = g6_copy(w, dst, g6_history(k), G6_SURFACE_BYTES);
        w = g6_copy(w, g6_base + G6_POST, g6_base + latch, 4);
    }
    if (pass == G6_MID)
        w = g6_copy(w, ui + 407 * 4, g6_base + G6_GATE, 8);
    uint32_t threads[] = {256, 1, 1};
    uint32_t code[] = {g6_base >> 8, g6_base >> 40};
    uint32_t res[] = {GTAVI_BLEND_RSRC1, (GTAVI_BLEND_RSRC2_LLVM & ~(31u << 1)) | 24 | 128};
    uint32_t user[] = {0, 0, g6_base, g6_base >> 32, G6_CLEAN, 0x31016fac,
                       dst, dst >> 32, G6_SURFACE_BYTES, 0x31016fac, latch, pass == G6_MID};
    w = sh(w, 0xb81c, 3, threads);
    w = sh(w, 0xb830, 2, code);
    w = sh(w, 0xb848, 2, res);
    w = sh(w, 0xb900, 12, user);
    w[0] = 0xc0031500u; w[1] = G6_CAPACITY; w[2] = 1; w[3] = 1; w[4] = 0x8041;
    w[5] = 0xc0004600u; w[6] = 0x407;
    w = barrier(w + 7, mark, val++);
    if (pass == G6_REAL)
        w = g6_copy(w, g6_base + latch, g6_base + G6_DONE + 4 * k, 4);
    return w;
}
