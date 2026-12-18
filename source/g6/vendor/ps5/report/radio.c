/* radio.c - see radio.h. The fields and their checks are gta6-subprobe's (src/gta6sub.c, tick and nearby), without
 * the subtitle lookup, which moved to the server (server/gta6srv/radio.py).
 *   radio object [eboot+0xDCEC6C0]: +0xF68 current station, +0x1008 radio on, +0xD6C clock (ms, pauses with the game)
 *   station list at +0x40 (count +0x840); station: +0x14 u32 count, +0x20 inline list of active objects
 *   playback slot (vtable rva 0xA331668): +0x54 state (5 = playing), +0x2C clock at play start,
 *                                          [+0x2F8] metadata record 0x0F, its u32 +8 = clip hash
 *   DJ voice-over (vtable rva 0xA331468): +0x54 state, +0x114 context hash, +0x11C take, +0x124 duration ms
 *   voiced array +0xA20: 21 x {u64 track, u64 voice}; track +0x78 station; voice +0x40 priority
 * SPDX-License-Identifier: GPL-3.0-only */
#include "radio.h"
#include "game.h"
#include "util.h"

#include <string.h>

#define OBJ_RVA   0xDCEC6C0u
#define O_LIST    0x40u
#define O_COUNT   0x840u
#define ST_MAX    256u
#define O_CLOCK   0xD6Cu
#define O_CUR     0xF68u
#define O_ON      0x1008u
#define ST_ACNT   0x14u
#define ST_ALIST  0x20u
#define ACT_MAX   32u
#define VT_SLOT   0xA331668u
#define VT_VOICE  0xA331468u
#define OB_N      0x300u
#define O_VOICED  0xA20u
#define N_VOICED  21
#define T_ST      0x78u
#define NEAR_MAX  3

static uint64_t g_obj;
static uint64_t g_list[ST_MAX];          /* station pointers, refreshed with the voiced array */
static uint32_t g_nst;
/* A missing sample can be a failed read. Measure gaps on the pausable game clock. */
#define VOICE_GAP_MS 350u
typedef struct { uint64_t obj; uint32_t ctx, take, start, last; } voice_seen;
static voice_seen g_vseen[ACT_MAX];
static uint64_t g_voice_station;
static uint32_t g_prev_clock;

int radio_init(void) {
    g_obj = rq(g_base + OBJ_RVA);
    uint32_t c = g_obj ? rdw(g_obj + O_COUNT) : 0;
    memset(g_vseen, 0, sizeof g_vseen);
    g_voice_station = 0;
    g_nst = 0;
    return g_obj && c && c <= ST_MAX ? 0 : -1;
}

static void stations_refresh(void) {
    uint32_t n = rdw(g_obj + O_COUNT);
    if (n > ST_MAX) n = ST_MAX;
    if (rd(g_obj + O_LIST, g_list, 8u * n)) n = 0;
    g_nst = n;
}

static int station_index(uint64_t sp) {
    for (uint32_t i = 0; i < g_nst; i++) if (g_list[i] == sp) return (int)i;
    return -1;
}

static g6_radio_item *add(radio_msg *m) {
    if (m->h.n_items >= RADIO_ITEMS_MAX) return NULL;
    g6_radio_item *it = &m->it[m->h.n_items++];
    memset(it, 0, sizeof *it);
    return it;
}

/* the song or segment a station plays right now (latest playing slot); heap reads checked */
static int station_slot(uint64_t sp, uint32_t clock, uint32_t *clip, uint32_t *pos) {
    static uint8_t st[ST_ALIST + 8 * ACT_MAX], ob[OB_N];
    if (rd_safe(sp, st, sizeof st)) return 0;
    uint32_t cnt = u32at(st, ST_ACNT), best = 0;
    int have = 0;
    if (cnt > ACT_MAX) cnt = ACT_MAX;
    for (uint32_t k = 0; k < cnt; k++) {
        uint64_t o = u64at(st, ST_ALIST + 8 * k);
        if (!plausible_ptr(o) || rd_safe(o, ob, sizeof ob)) continue;
        if (u64at(ob, 0) - g_base != VT_SLOT || u32at(ob, 0x54) != 5) continue;
        uint32_t s0 = u32at(ob, 0x2C);
        if (!s0 || s0 > clock || (have && s0 < best)) continue;
        uint8_t rec[12];
        uint64_t r = u64at(ob, 0x2F8);
        if (!plausible_ptr(r) || rd_safe(r, rec, sizeof rec) || rec[0] != 0x0F) continue;
        best = s0; have = 1; *clip = u32at(rec, 8); *pos = clock - s0;
    }
    return have;
}

static uint32_t voice_position(uint64_t obj, uint32_t ctx, uint32_t take, uint32_t dur, uint32_t clock) {
    voice_seen *oldest = g_vseen;
    for (unsigned i = 0; i < ACT_MAX; i++) {
        voice_seen *v = &g_vseen[i];
        if (v->obj == obj) {
            /* A long polling interval alone is not evidence of replay. Require an
             * intervening snapshot without this object before discarding its start. */
            int missing = v->last != g_prev_clock;
            if (v->ctx != ctx || v->take != take ||
                (missing && (clock - v->last > VOICE_GAP_MS || g_prev_clock - v->start >= dur)))
                *v = (voice_seen){obj, ctx, take, clock, clock};
            v->last = clock;
            return clock - v->start;
        }
        if (!v->obj || (oldest->obj && v->last < oldest->last)) oldest = v;
    }
    *oldest = (voice_seen){obj, ctx, take, clock, clock};
    return 0;
}

/* the player's station: the newest playing slot, and every DJ voice-over playing over it */
static void player(radio_msg *m, uint64_t cur, uint32_t clock, int gst) {
    static uint8_t st[ST_ALIST + 8 * ACT_MAX], ob[OB_N];
    if (rd(cur, st, sizeof st)) return;
    uint32_t cnt = u32at(st, ST_ACNT), best_start = 0, m_clip = 0, m_pos = 0;
    int have_music = 0;
    if (cnt > ACT_MAX) cnt = ACT_MAX;
    for (uint32_t k = 0; k < cnt; k++) {
        uint64_t o = u64at(st, ST_ALIST + 8 * k);
        if (!plausible_ptr(o) || rd(o, ob, OB_N)) continue;
        uint64_t vt = u64at(ob, 0) - g_base;
        if (u32at(ob, 0x54) != 5) continue;
        if (vt == VT_SLOT) {
            uint32_t s0 = u32at(ob, 0x2C);
            if (!s0 || s0 > clock || (have_music && s0 < best_start)) continue;
            uint8_t rec[12];
            uint64_t r = u64at(ob, 0x2F8);
            if (!plausible_ptr(r) || rd(r, rec, sizeof rec) || rec[0] != 0x0F) continue;
            best_start = s0; have_music = 1; m_clip = u32at(rec, 8); m_pos = clock - s0;
        } else if (vt == VT_VOICE) {
            uint32_t ctx = u32at(ob, 0x114), take = u32at(ob, 0x11C), dur = u32at(ob, 0x124);
            uint32_t pos = voice_position(o, ctx, take, dur, clock);
            if (pos > dur + 1500) continue;
            g6_radio_item *it = add(m);
            if (!it) continue;
            it->type = G6_RADIO_VOICE; it->src = G6_SRC_PLAYER; it->station = (int16_t)gst;
            it->ctx = ctx; it->take = take; it->dur_ms = dur; it->pos_ms = pos;
        }
    }
    g_prev_clock = clock;
    if (have_music) {
        g6_radio_item *it = add(m);
        if (it) {
            it->type = G6_RADIO_SLOT; it->src = G6_SRC_PLAYER; it->station = (int16_t)gst;
            it->clip = m_clip; it->pos_ms = m_pos;
        }
    }
}

/* stations heard around the player other than the player's own: the stations of the tracks that have a voice.
 * The voiced array is read once a second; the stations' slots on every call. */
static void nearby(radio_msg *m, uint64_t player_station, uint32_t clock) {
    static uint64_t em_st[NEAR_MAX];
    static uint32_t em_k[NEAR_MAX];
    static int n_em;
    static uint64_t last_us;
    uint64_t t = now_us();
    if (t - last_us >= 1000000) {
        static uint8_t va[16 * N_VOICED], ob[0x80];
        last_us = t;
        n_em = 0;
        stations_refresh();
        if (!rd_safe(g_obj + O_VOICED, va, sizeof va)) {
            for (int i = 0; i < N_VOICED; i++) {
                uint64_t tr = u64at(va, 16 * i), v = u64at(va, 16 * i + 8), sp;
                uint32_t vk = 0;
                if (!tr || !plausible_ptr(tr) || rd_safe(tr, ob, sizeof ob)) continue;
                sp = u64at(ob, T_ST);
                if (!plausible_ptr(sp) || sp == player_station) continue;
                /* the u16 the game gave when it voiced the track: ranks kinds (a club 8, cars 5, others 1, 0), not
                 * distance, so the one heard is usually but not always first; the server confirms by audio */
                if (plausible_ptr(v)) rd_safe(v + 0x40, &vk, 4);
                vk &= 0xFFFF;
                int dup = -1;
                for (int j = 0; j < n_em; j++) if (em_st[j] == sp) dup = j;
                if (dup >= 0) { if (vk > em_k[dup]) em_k[dup] = vk; }
                else if (n_em < NEAR_MAX) { em_st[n_em] = sp; em_k[n_em] = vk; n_em++; }
                else {
                    int lo = 0;
                    for (int j = 1; j < n_em; j++) if (em_k[j] < em_k[lo]) lo = j;
                    if (vk > em_k[lo]) { em_st[lo] = sp; em_k[lo] = vk; }
                }
            }
        }
    }
    for (int i = 0; i < n_em; i++) {
        uint32_t clip, pos;
        if (!station_slot(em_st[i], clock, &clip, &pos)) continue;
        g6_radio_item *it = add(m);
        if (!it) break;
        it->type = G6_RADIO_SLOT; it->src = G6_SRC_NEARBY; it->station = (int16_t)station_index(em_st[i]);
        it->clip = clip; it->pos_ms = pos; it->priority = (uint16_t)em_k[i];
    }
}

uint32_t radio_read(radio_msg *m, int with_nearby) {
    uint8_t on = 0;
    memset(&m->h, 0, sizeof m->h);
    m->h.station = -1;
    if (!g_nst) stations_refresh();
    uint64_t cur = rq(g_obj + O_CUR);
    uint32_t clock;
    if (rd(g_obj + O_ON, &on, 1) || rd(g_obj + O_CLOCK, &clock, sizeof clock)) return sizeof m->h;
    if (!on || (cur && cur != g_voice_station) || clock < g_prev_clock) {
        memset(g_vseen, 0, sizeof g_vseen);
        g_voice_station = on ? cur : 0;
        g_prev_clock = clock;
    }
    m->h.clock_ms = clock;
    m->h.n_stations = (uint16_t)g_nst;
    if (on && cur) {
        int gst = station_index(cur);
        if (gst < 0) { stations_refresh(); gst = station_index(cur); }
        m->h.on = 1;
        m->h.station = (int16_t)gst;
        player(m, cur, clock, gst);
    }
    if (with_nearby) nearby(m, on ? cur : 0, clock);
    return (uint32_t)(sizeof m->h + sizeof m->it[0] * m->h.n_items);
}
