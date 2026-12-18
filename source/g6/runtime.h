// SPDX-License-Identifier: GPL-3.0-only
// Runs only on the LPZ menu/control thread. Nothing here runs on SetFlip.
#pragma once
#include "../shared/pool_constants.h"
#include "budget.h"
#include "pump.h"

static g6_pump g6_tx;
static unsigned g6_epoch;
static int g6_budget, g6_fault, g6_resume;
static unsigned g6_clear;
static uint64_t g6_alloc(uint32_t kind, uint64_t original) {
    return original + (g6_budget && g6_enabled && kind == 10 && ex_mode(kind) == 2 &&
        g_out_w == 3840 && g_out_h == 2160 ? G6_EXTRA_BYTES : 0);
}
static int g6_reserved(pid_t pid) {
    if (!g6_requested(pid)) return 0;
    for (int i = 0; i < 10; ++i) {
        uint64_t v;
        if (g6_read(pid, BASE + POOL_RVAS[i], &v, sizeof v) ||
            v != POOL_STOCK - G6_POOL_BYTES - G6_EXTRA_BYTES) return 0;
    }
    return 1;
}
static void g6_detach(void) {
    g6_set_output(0, 0);
    g6_base = 0;
    g6_tx = (g6_pump){0};
    g6_fault = g6_resume = 0;
    g6_clear = 0;
}
static void g6_prepare(pid_t pid, FILE *f, const struct mh_state *s) {
    g6_detach();
    if (!g6_budget || !g6_enabled || !g_disp0_ok || s->stage != 3 || !s->va ||
        s->pipe_kind != 10 || g_lp != &EXB || s->ex_order != 2 || !g_gen2 ||
        g_out_w != 3840 || g_out_h != 2160 || s->fmt != g_disp0.fmt ||
        (s->fmt != 24 && s->fmt != 28) || s->size != g_lp->total + G6_EXTRA_BYTES) return;
    uint64_t base = s->va + g_lp->total;
    if (base < s->va || base > (1ull << 48) - G6_EXTRA_BYTES ||
        (base | g_game[0] | g_game[1] | g_gen | g_gen2) & 0xffffu) return;
    static uint32_t control[G6_POST / 2];
    _Static_assert(sizeof gtavi_blend_isa <= G6_POST && G6_GATE + 8 <= sizeof control, "control layout");
    memcpy(control, gtavi_blend_isa, sizeof gtavi_blend_isa);
    if (upload(pid, base, control, sizeof control, f, "G6")) return;
    g6_base = base;
    fprintf(f, "G6: native 4K XRS %s, %u tiles, generation %u\n", g_hdr ? "HDR" : "SDR", G6_CAPACITY, g6_epoch + 1);
}
static int g6_write(pid_t pid, unsigned off, const void *src, unsigned len) {
    if (!g6_base || off < G6_POST || off > G6_CLEAN || len > G6_CLEAN - off || fg_stopped(pid)) return -1;
    return kernel_proc_copyin(pid, src, g6_base + off, len);
}
static void g6_tick(pid_t pid, FILE *f, uint64_t us) {
    unsigned id = 0;
    const g6_picture *pic = g6_take(&id);
    if (!g6_base || g6_fault) {
        if (pic) g6_finish(0);
        return;
    }
    if ((!g6_enabled && g6_output()) || g6_resume) {
        g6_resume = 0;
        g6_set_output(0, 0);
        // Wait for the clear to retire before reusing a bank on re-enable.
        g6_clear = ((++g6_tx.serial & 0xffffffu) << 8) | 3u;
        if (g6_write(pid, G6_POST, &g6_clear, sizeof g6_clear)) goto fail;
        g6_tx.pending = 0;
        g6_tx.step = 0;
    }
    if (g6_clear && g6_enabled) {
        unsigned clear_done[2];
        if (pic) { g6_finish(0); return; }
        if (fg_stopped(pid) || g6_read(pid, g6_base + G6_DONE, clear_done, sizeof clear_done)) goto fail;
        if (!g6_seen(g6_clear, clear_done)) return;
        g6_clear = 0;
    }
    if (g6_enabled && !g6_output()) {
        if (fg_stopped(pid) || !g6_start()) goto fail;
        g6_set_output((++g6_epoch << 2) | (g_hdr << 1) | 1, pid);
    }
    if (!pic) return;
    if (!id || id != g6_output()) { g6_finish(0); return; }
    unsigned done[2];
    if (fg_stopped(pid) || g6_read(pid, g6_base + G6_DONE, done, sizeof done)) goto fail;
    if (g6_tx.pending) {
        if (g6_seen(g6_tx.token, done)) {
            g6_tx.pending = 0;
            g6_finish(us);
        } else if (us - g6_tx.started > 550000) goto late;
        return;
    }
    if (!g6_tx.step) {
        if (!g6_valid(&pic->h)) goto fail;
        g6_tx.started = us;
        g6_tx.bank = g6_free_bank(done);
        if (g6_tx.bank >= G6_BANKS) goto fail;
    }
    unsigned b = g6_tx.bank, count = pic->h.count;
    unsigned bytes = count * (OVL_TILE_BYTES + (g_hdr ? OVL_TILE_TEXELS : 0));
    if (us - g6_tx.started > 550000) goto late;
    if (g6_tx.step < bytes) {
        unsigned off = g6_tx.step;
        unsigned n = bytes - off;
        if (n > 256 * 1024) n = 256 * 1024;
        unsigned colours = count * OVL_TILE_BYTES;
        if (off < colours && n > colours - off) n = colours - off;
        if (off >= colours) off += (G6_CAPACITY - count) * OVL_TILE_BYTES;
        if (g6_write(pid, g6_pixels(b) + off, (const uint8_t *)pic->pixels + off, n)) goto fail;
        g6_tx.step += n;
        if (g6_tx.step < bytes) return;
    }
    ovl_job jobs[G6_CAPACITY];
    g6_jobs(jobs, &pic->h, b, g_hdr);
    if (count && g6_write(pid, g6_table(b), jobs, count * sizeof *jobs)) goto fail;
    g6_tx.token = g6_next_token(&g6_tx, count, done);
    if (g6_write(pid, G6_POST, &g6_tx.token, 4)) goto fail;
    g6_tx.pending = 1;
    g6_tx.step = 0;
    return;
late:
    // No GPU progress, e.g. during a load. Let the server drop this update
    // and wait for a clear to retire before accepting a new output epoch.
    g6_resume = 1;
    g6_finish(0);
    fprintf(f, "G6: display timeout, waiting for real frames\n");
    return;
fail:
    g6_set_output(0, 0);
    g6_fault = 1;
    if (pic) g6_finish(0);
    unsigned zero = 0;
    g6_write(pid, G6_POST, &zero, 4);
    fprintf(f, "G6: stopped subtitle delivery after transfer error\n");
}
