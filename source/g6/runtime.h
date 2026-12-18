// SPDX-License-Identifier: GPL-3.0-only
// Runs only on the LPZ menu/control thread. Nothing here runs on SetFlip.
#pragma once
#include "../shared/pool_constants.h"
#include "budget.h"
#include "pump.h"
#include <stdarg.h>
#include <unistd.h>
#ifdef G6_EMBEDDED
// Publication uses trylock, never waits for the report producer.
int net_claim(uint32_t version);
void net_layer_unlock(void);
#endif

static g6_pump g6_tx;
static unsigned g6_posts, g6_shows;
// Synced to disk: on 12-18 two sessions with subtitles ended in a crash that left the LPZ log empty.
static void g6_note(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fflush(f);
    fsync(fileno(f));
}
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
    g6_note(f, "G6: native 4K XRS %s, %u tiles, generation %u, base %#lx\n", g_hdr ? "HDR" : "SDR", G6_CAPACITY, g6_epoch + 1,
            (unsigned long)base);
}
static int g6_write(pid_t pid, unsigned off, const void *src, unsigned len) {
    if (!g6_base || (off != G6_POST && off != G6_CLOCK) || len != sizeof(uint32_t) || fg_stopped(pid)) return -1;
    return kernel_proc_copyin(pid, src, g6_base + off, len);
}
// Bulk data (tile pixels, job tables) goes through LPZ's staging area like every other LPZ upload: the CPU never
// writes the GPU allocation directly. On 12-18 the console rebooted on the first direct 64 KiB+ pixel copyin into
// it (the 4-byte control words at G6_POST..G6_DONE had worked), before the POST that would have used them.
#define G6_XFER 0xF0000u   // mihawk/sub.h MH_STG_XFER: one staging transfer
#ifdef MH_STG_XFER
_Static_assert(G6_XFER == MH_STG_XFER, "staging transfer size");
#endif
static int g6_upload(pid_t pid, unsigned off, const void *src, unsigned len, FILE *f) {
    if (!g6_base || off < G6_TABLE || off > G6_CLEAN || len > G6_CLEAN - off || len > G6_XFER) return -1;
    return upload(pid, g6_base + off, src, len, f, NULL);
}
static void g6_tick(pid_t pid, FILE *f, uint64_t us) {
    unsigned id = 0;
    const g6_picture *pic = g6_take(&id);
    if (!g6_base || g6_fault) {
        if (pic) g6_finish(0);
        return;
    }
    int enabled = g6_enabled;
#ifdef G6_EMBEDDED
    enabled = enabled && !g6_stopping();
#endif
    if ((!enabled && g6_output()) || g6_resume) {
        g6_resume = 0;
        g6_set_output(0, 0);
        // Wait for the clear to retire before reusing a bank on re-enable.
        g6_clear = ((++g6_tx.serial & 0xffffffu) << 8) | 3u;
        if (g6_write(pid, G6_POST, &g6_clear, sizeof g6_clear)) goto fail;
        // A clear can retire on just one index. Keep backing[] until the
        // other index no longer references its previous Sync picture.
        g6_tx.pending = g6_tx.step = 0;
#ifdef G6_EMBEDDED
        g6_tx.staged = g6_tx.animated = g6_tx.set_id = g6_tx.last_pixels = 0;
#endif
    }
    if (g6_clear && enabled) {
        unsigned clear_done[2];
        if (pic) { g6_finish(0); return; }
        if (fg_stopped(pid) || g6_read(pid, g6_base + G6_DONE, clear_done, sizeof clear_done)) goto fail;
        if (!g6_seen(g6_clear, clear_done)) return;
        g6_clear = 0;
    }
    if (enabled && !g6_output()) {
        if (fg_stopped(pid)) goto fail;
        g6_note(f, "G6: starting report and output (loading veil lifted)\n");
        if (!g6_start()) {   // report.log stays silent when another report holds its single-instance port
            g6_note(f, "G6: report did not start (another report running, or server.txt / audio init failed)\n");
            goto fail;
        }
        g6_set_output((++g6_epoch << 2) | (g_hdr << 1) | 1, pid);
        g6_note(f, "G6: output %#x live\n", g6_output());
    }
#ifdef G6_EMBEDDED
    // The solo DMA samples this clock with POST. Both generated passes
    // read that same pair, including a later Sync rewrite.
    uint32_t clock_ms = (uint32_t)(us / 1000);
    if (g6_tx.animated && g6_write(pid, G6_CLOCK, &clock_ms, 4)) goto fail;
#endif
    if (!pic) return;
    if (!id || id != g6_output()) { g6_finish(0); return; }
    unsigned done[2];
    if (fg_stopped(pid) || g6_read(pid, g6_base + G6_DONE, done, sizeof done)) goto fail;
    if (g6_tx.pending) {
        if (g6_seen(g6_tx.token, done)) {
            if (++g6_shows <= 5 || g6_shows % 200 == 0)
                g6_note(f, "G6: shown #%u token %#x after %lu us\n", g6_shows, g6_tx.token, (unsigned long)(us - g6_tx.started));
            g6_tx.pending = 0;
#ifdef G6_EMBEDDED
            g6_tx.set_id = pic->set_id;
            g6_tx.last_pixels = g6_tx.pixel_bank;
#endif
            g6_finish(us);
        } else if (us - g6_tx.started > 550000) goto late;
        return;
    }
    unsigned count = pic->h.count, njobs = count;
    unsigned bytes = count * (OVL_TILE_BYTES + (g_hdr ? OVL_TILE_TEXELS : 0));
#ifdef G6_EMBEDDED
    if (count > G6_CAPACITY || pic->njobs < count || pic->njobs > G6_MAX_JOBS) goto fail;
    njobs = pic->njobs;
    if (pic->reuse) bytes = 0;
    if (g6_tx.staged) goto publish;
#else
    if (!g6_valid(&pic->h)) goto fail;
#endif
    if (!g6_tx.step) {
        g6_tx.started = us;
        g6_tx.bank = g6_free_bank(done);
        if (g6_tx.bank >= G6_BANKS) goto fail;
#ifdef G6_EMBEDDED
        if (pic->reuse && g6_tx.set_id != pic->reuse) { g6_finish(0); return; }
        g6_tx.pixel_bank = pic->reuse ? g6_tx.last_pixels : g6_free_pixels(&g6_tx, done);
        if (g6_tx.pixel_bank >= G6_BANKS) goto fail;
#endif
    }
    unsigned b = g6_tx.bank;
#ifdef G6_EMBEDDED
    b = g6_tx.pixel_bank;
#endif
    if (us - g6_tx.started > 550000) goto late;
    if (g6_tx.step < bytes) {
        if (!g6_tx.step && (g6_posts < 20 || g6_posts % 200 == 0))
            g6_note(f, "G6: upload set %u: %u tiles, %u bytes, pixel bank %u, table bank %u\n", g6_posts + 1, count, bytes,
                    b, g6_tx.bank);
        unsigned off = g6_tx.step;
        unsigned n = bytes - off;
        if (n > G6_XFER) n = G6_XFER;
        unsigned colours = count * OVL_TILE_BYTES;
        if (off < colours && n > colours - off) n = colours - off;
        if (off >= colours) off += (G6_CAPACITY - count) * OVL_TILE_BYTES;
        if (g6_upload(pid, g6_pixels(b) + off, (const uint8_t *)pic->pixels + off, n, f)) goto fail;
        g6_tx.step += n;
        // The table shares this tick's staging budget, even on the final pixel chunk.
        if (g6_tx.step < bytes || G6_XFER - n < G6_TABLE_STEP) return;
    }
    ovl_job jobs[G6_TABLE_STEP / sizeof(ovl_job)];
    unsigned table_bytes = njobs * sizeof *jobs;
#ifdef G6_EMBEDDED
    memcpy(jobs, pic->jobs, njobs * sizeof *jobs);
    if (pic->scaled) {   // the shader reads the map right after the last job (subs_blend_cs.ll: joff + count * 32)
        memcpy((uint8_t *)jobs + table_bytes, pic->scale_map, OVL_SCALE_MAP);
        table_bytes += OVL_SCALE_MAP;
    }
    for (unsigned j = 0; j < count; ++j) {
        jobs[j].col_off += g6_pixels(b);
        if (g_hdr) jobs[j].alpha_off += g6_pixels(b);
    }
    g6_tx.backing[g6_tx.bank] = b;
#else
    g6_jobs(jobs, &pic->h, b, g_hdr);
#endif
    if (njobs && g6_upload(pid, g6_table(g6_tx.bank), jobs, table_bytes, f)) goto fail;
    g6_tx.token = g6_next_token(&g6_tx, njobs, done);
#ifdef G6_EMBEDDED
    g6_tx.staged = 1;
publish:
    // A new immediate full set, disconnect or song change cancels staged
    // content. Only hold the layer lock for final publication, never for DMA.
    switch (net_claim(pic->version)) {
    case 0: return;
    case -1:
        g6_tx.staged = g6_tx.step = 0;
        g6_finish(0);
        return;
    }
    if (us < pic->due) { net_layer_unlock(); return; }
    if (++g6_posts <= 20 || g6_posts % 200 == 0)
        g6_note(f, "G6: post #%u token %#x tiles %u jobs %u bank %u pixels %u reuse %u bytes %u\n", g6_posts, g6_tx.token,
                count, njobs, g6_tx.bank, g6_tx.pixel_bank, pic->reuse, bytes);
    int failed = (pic->animated && !g6_tx.animated && g6_write(pid, G6_CLOCK, &clock_ms, 4)) ||
                 g6_write(pid, G6_POST, &g6_tx.token, 4);
    net_layer_unlock();
    if (failed) goto fail;
    g6_tx.animated = pic->animated;
    g6_tx.staged = 0;
#else
    if (g6_write(pid, G6_POST, &g6_tx.token, 4)) goto fail;
#endif
    g6_tx.started = us;
    g6_tx.pending = 1;
    g6_tx.step = 0;
    return;
late:
    // No GPU progress, e.g. during a load. Let the server drop this update
    // and wait for a clear to retire before accepting a new output epoch.
    g6_resume = 1;
    g6_finish(0);
    g6_note(f, "G6: display timeout, waiting for real frames\n");
    return;
fail:
    g6_set_output(0, 0);
    g6_fault = 1;
    if (pic) g6_finish(0);
    unsigned zero = 0;
    g6_write(pid, G6_POST, &zero, 4);
    g6_note(f, "G6: stopped subtitle delivery after transfer error\n");
}
