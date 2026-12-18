/* waves.c - see waves.h. A C port of RageReader::init/bank/snapshot from bemfavivaEC807E52/gtavi-ps5-native-subs
 * (src/ps5/rage_tracker.cpp, GPL-3.0-or-later; offsets from its docs/PS5_OFFSETS.md, PPSA38500 01.002.001).
 * The mixer trace (voices, sends, bus refs, pad speaker) is not ported yet: G6_WF_ROUTED / G6_WF_PAD, group, refs
 * and peak stay 0.
 *   wave pool   eboot+0xDD33F80: {u64 objects, u32 capacity 1280, u32 stride 0x2F0}; object +0x68 {i16 bank, u16 index}
 *   active mask eboot+0xDD2CBB0: 1280 bits; cursors eboot+0xDD2EF58: 1280 x {u32 total, current, unknown, format}
 *   (mask, cursors and pool header are one region: cursors at +0x23A8, pool at +0x73D0, read in one go)
 *   bank pool   [eboot+0xDD79E00], stride 0x870: bank +8 resource, resource +0x30 directory 'ADAT'
 *   speech directory (flags 0xFF020001): entry = u32 at directory + 16 + 4 * index
 *   stem directory   (flags 0xFF250001, header size 64 or 72, word 11 >> 24 == 'H', word 13 >> 24 == 'U'): word 9
 * SPDX-License-Identifier: GPL-3.0-only */
#include "waves.h"
#include "game.h"
#include "util.h"

#include <string.h>

#define WAVE_POOL   0x0DD33F80u
#define ACTIVE_MASK 0x0DD2CBB0u
#define BANK_POOL   0x0DD79E00u
#define SLOTS       1280u
#define STRIDE      0x2F0u
#define BANK_STRIDE 0x870u
#define BANK_MAX    1024u
#define PAIR_OFF    0x68u
#define CURSOR_GAP  0x23A8u
#define POOL_IN_REG 0x73D0u
#define REGION      0x73E0u
#define ADAT        0x54414441u
#define F_SPEECH    0xFF020001u
#define F_STEM      0xFF250001u
#define ID_MASK     0x1FFFFFFFu
#define DT_MIN_US   50000u
#define DT_MAX_US   400000u

typedef struct { uint32_t pass; int ok; uint64_t resource, directory; uint32_t h[16]; } bank_t;
typedef struct { int valid; uint16_t bank, index; uint64_t resource, directory; uint32_t h[16]; uint32_t total, format, current; } prev_t;

static int g_ready;
static uint64_t g_objects, g_banks, g_prev_us;
static uint32_t g_pass;
static uint8_t g_region[REGION];
static prev_t g_prevs[SLOTS];
static bank_t g_bank[BANK_MAX];
static waves_stats g_st;

static int plausible(uint64_t p) { return p >= g_base && p < 0x800000000000ull && !(p & 7u); }
static uint32_t sps(uint32_t f) { return (f & 0xFFFFu) * ((f >> 16) & 3u); }
static int cursor_valid(uint32_t total, uint32_t current, uint32_t f) {
    uint32_t ch = (f >> 16) & 3u;
    return (f & 0x80000u) && (f & 0xFFFFu) >= 8000u && ch && ch <= 2u && total && total != UINT32_MAX &&
           current != UINT32_MAX && (uint64_t)current <= (uint64_t)total + sps(f);
}
static uint32_t ms_of(uint32_t samples, uint32_t speed) {
    return (uint32_t)(((uint64_t)samples * 1000u + speed / 2u) / speed);
}

int waves_init(void) {
    uint8_t pool[16];
    uint64_t banks = 0;
    g_ready = 0;
    if (rd(g_base + WAVE_POOL, pool, 16) || rd(g_base + BANK_POOL, &banks, 8)) return -1;
    g_objects = u64at(pool, 0);
    if (u32at(pool, 8) != SLOTS || u32at(pool, 12) != STRIDE || !plausible(g_objects) || !plausible(banks)) return -1;
    g_banks = banks;
    memset(g_prevs, 0, sizeof g_prevs);
    memset(g_bank, 0, sizeof g_bank);
    memset(&g_st, 0, sizeof g_st);
    g_pass = 0; g_prev_us = 0;
    g_ready = 1;
    return 0;
}

static const bank_t *bank(uint32_t slot) {
    if (slot >= BANK_MAX) return NULL;
    bank_t *b = &g_bank[slot];
    if (b->pass == g_pass) return b;
    b->pass = g_pass; b->ok = 0;
    if (rd_mapped(g_banks + (uint64_t)slot * BANK_STRIDE + 8u, &b->resource, 8) || !plausible(b->resource) ||
        rd_mapped(b->resource + 0x30u, &b->directory, 8) || !plausible(b->directory) ||
        rd_mapped(b->directory, b->h, 16) || b->h[0] != ADAT)
        return b;
    memset(b->h + 4, 0, 48);
    if (b->h[1] == F_STEM && (b->h[3] == 64u || b->h[3] == 72u) && rd_mapped(b->directory + 16u, b->h + 4, 48)) return b;
    b->ok = 1;
    return b;
}

uint32_t waves_read(waves_msg *m, uint64_t now_us) {
    memset(&m->h, 0, sizeof m->h);
    if (!g_ready) return sizeof m->h;
    if (++g_pass == 0) g_pass = 1;
    g_st.passes++;
    g_st.active = g_st.assigned = g_st.adat = g_st.keys = g_st.timed = g_st.changed = g_st.unsupported = 0;
    g_st.dropped = 0;
    uint64_t banks = 0;
    if (rd(g_base + BANK_POOL, &banks, 8) || !plausible(banks) || rd(g_base + ACTIVE_MASK, g_region, REGION) ||
        u64at(g_region, POOL_IN_REG) != g_objects || u32at(g_region, POOL_IN_REG + 8) != SLOTS ||
        u32at(g_region, POOL_IN_REG + 12) != STRIDE) {
        g_st.layout_failures++;
        return sizeof m->h;
    }
    if (banks != g_banks) {                /* the bank array moved: nothing cached from it stays valid */
        g_banks = banks;
        memset(g_bank, 0, sizeof g_bank);
        memset(g_prevs, 0, sizeof g_prevs);
    }
    uint64_t dt = g_prev_us && now_us > g_prev_us ? now_us - g_prev_us : 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        prev_t *pv = &g_prevs[i];
        if (!((g_region[i >> 3] >> (i & 7u)) & 1u)) { pv->valid = 0; continue; }
        g_st.active++;
        uint16_t pair[2];
        uint64_t pair_va = g_objects + (uint64_t)i * STRIDE + PAIR_OFF;
        if (rd_mapped(pair_va, pair, 4) || pair[0] >= BANK_MAX || pair[1] == 0xFFFFu) { pv->valid = 0; continue; }
        g_st.assigned++;
        const bank_t *bk = bank(pair[0]);
        if (!bk || !bk->ok) { pv->valid = 0; continue; }
        g_st.adat++;
        const uint32_t *h = bk->h;
        uint8_t mode = 0;
        uint32_t entry = 0;
        int ok = pair[1] < h[2];
        if (ok && h[1] == F_SPEECH) {
            mode = G6_WAVE_SPEECH;
            ok = !rd_mapped(bk->directory + 16u + 4u * (uint64_t)pair[1], &entry, 4);
        } else if (ok && h[1] == F_STEM && (h[3] == 64u || h[3] == 72u) && h[11] >> 24 == 0x48u && h[13] >> 24 == 0x55u) {
            mode = G6_WAVE_STEM;
            entry = h[9];
        } else {
            ok = 0;
        }
        if (!ok || !(entry & ID_MASK)) { g_st.unsupported++; pv->valid = 0; continue; }
        {   /* the identity again, after the key read: pair, chain, directory header, active bit */
            uint16_t q[2];
            uint64_t res = 0, dir = 0;
            uint32_t hh[4];
            uint8_t mk = 0;
            if (rd_mapped(pair_va, q, 4) || q[0] != pair[0] || q[1] != pair[1] ||
                rd_mapped(g_banks + (uint64_t)pair[0] * BANK_STRIDE + 8u, &res, 8) || res != bk->resource ||
                rd_mapped(res + 0x30u, &dir, 8) || dir != bk->directory || rd_mapped(dir, hh, 16) || memcmp(hh, h, 16) ||
                rd(g_base + ACTIVE_MASK + (i >> 3), &mk, 1) || !((mk >> (i & 7u)) & 1u)) {
                g_st.changed++; pv->valid = 0; continue;
            }
        }
        g_st.keys++;
        uint32_t total = u32at(g_region, CURSOR_GAP + 16u * i), current = u32at(g_region, CURSOR_GAP + 16u * i + 4);
        uint32_t format = u32at(g_region, CURSOR_GAP + 16u * i + 12);
        int same = pv->valid && pv->bank == pair[0] && pv->index == pair[1] && pv->total == total && pv->format == format &&
                   pv->resource == bk->resource && pv->directory == bk->directory && !memcmp(pv->h, h, sizeof pv->h);
        int live = cursor_valid(total, current, format);
        int forward = same && live && cursor_valid(pv->total, pv->current, pv->format) && current > pv->current;
        uint32_t speed = sps(format);
        uint64_t expected = ((uint64_t)speed * dt + 500000u) / 1000000u;
        uint32_t delta = forward ? current - pv->current : 0u;
        int timed = forward && dt >= DT_MIN_US && dt <= DT_MAX_US && 10ull * delta >= 9ull * expected &&
                    10ull * delta <= 11ull * expected;
        g_st.timed += timed;
        if (n < WAVES_MAX) {
            g6_wave *w = &m->w[n++];
            int known = speed && total && total != UINT32_MAX;
            memset(w, 0, sizeof *w);
            w->slot = (uint16_t)i;
            w->mode = mode;
            w->flags = (uint8_t)((same ? G6_WF_SAME : 0) | (timed ? G6_WF_ON_RATE : 0));
            w->bank = pair[0];
            w->stream_index = mode == G6_WAVE_SPEECH ? (int16_t)pair[1] : 0;
            w->stream_id = entry & ID_MASK;
            w->duration_ms = known ? ms_of(total, speed) : 0;
            w->position_ms = known && current != UINT32_MAX ? ms_of(current > total ? total : current, speed) : 0;
            w->rate = format & 0xFFFFu;
            w->channels = (uint8_t)((format >> 16) & 3u);
        } else {
            g_st.dropped++;
        }
        pv->valid = 1; pv->bank = pair[0]; pv->index = pair[1]; pv->resource = bk->resource; pv->directory = bk->directory;
        memcpy(pv->h, h, sizeof pv->h);
        pv->total = total; pv->format = format; pv->current = current;
    }
    g_prev_us = now_us;
    m->h.n = n;
    return (uint32_t)(sizeof m->h + sizeof m->w[0] * n);
}

const waves_stats *waves_get_stats(void) { return &g_st; }
