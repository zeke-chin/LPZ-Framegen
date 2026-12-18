// SPDX-License-Identifier: GPL-3.0-only
// The real G6SP receiver, producer, transport and control tick. Fake GPU and
// game metadata only. Never opens a console connection or accesses a game.
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "client.h"
#include "net.h"
#include "game.h"
#include "overlay.h"
#include "util.h"
#define BASE 0x400000
typedef struct { char title_id[10]; } app_info_t;
static int sceKernelGetAppInfo(pid_t pid, app_info_t *i) {
    (void)pid; memcpy(i->title_id, "PPSA38500", 10); return 0;
}
pid_t g_pid = 42;
static int g_hdr, g6_enabled = 1, g_disp0_ok = 1;
static unsigned g_out_w = 3840, g_out_h = 2160;
static struct { int fmt; } g_disp0;
static struct pipe { uint64_t total; } EXB = {94ull<<20}, *g_lp = &EXB;
static uint64_t g_game[] = {0x100000000ull, 0x102000000ull};
static uint64_t g_gen = 0x104000000ull, g_gen2 = 0x106000000ull;
static struct mh_state { int stage, pipe_kind, ex_order, fmt; uint64_t va, size; } state;
static int ex_mode(unsigned k) { return k == 10 ? 2 : 0; }
static int fg_stopped(pid_t pid) { return pid != 42; }
static uint32_t *sh(uint32_t *w, uint32_t reg, int n, const uint32_t *v) {
    *w++ = 0xc0007600 | (n << 16); *w++ = (reg - 0xb000) / 4;
    memcpy(w, v, n * 4);
    return w + n;
}
static uint32_t *barrier(uint32_t *w, uint64_t mark, uint32_t val) {
    (void)mark; (void)val;
    memset(w, 0, 15*4);
    return w + 15;
}
#include "render.h"
static uint32_t memory[G6_CLEAN / 4];
static uint64_t tail;
static unsigned tick_bytes, table_off, table_bytes;
static int kernel_proc_copyin(pid_t pid, const void *src, uint64_t a, size_t n) {
    assert(pid == 42 && (a == tail + G6_POST || a == tail + G6_CLOCK) && n == 4);
    memcpy((char *)memory + (a-tail), src, n);
    return 0;
}
static int kernel_proc_copyout(pid_t pid, uintptr_t a, void *dst, size_t n) {
    if (a < tail) return -1;
    assert(pid == 42 && n <= sizeof memory && a-tail <= sizeof memory-n);
    memcpy(dst, (char *)memory + (a-tail), n);
    return 0;
}
static int upload(pid_t pid, uint64_t a, const void *p, uint64_t n, FILE *f, const char *msg) {
    (void)f; (void)msg;
    assert(pid == 42 && a >= tail && n <= sizeof memory && a-tail <= sizeof memory-n);
    tick_bytes += n;
    if (a >= tail + G6_TABLE && a < tail + G6_PIXELS) {
        assert(n <= G6_TABLE_STEP);
        table_off = a - tail;
        table_bytes = n;
    }
#ifdef G6_EMBEDDED
    if (a >= tail + G6_PIXELS) {
        unsigned id;
        const g6_picture *pic = g6_take(&id);
        assert(pic && !pic->reuse);
        if (pic->set_id == 10) assert(now_us() < pic->due);
    }
#endif
    memcpy((char *)memory + (a-tail), p, n);
    return 0;
}
#include "runtime.h"
static void tick(uint64_t us) {
    tick_bytes = 0;
    g6_tick(42, stderr, us);  // LPZ still owns the output after the reporter clears g_pid.
    assert(tick_bytes <= G6_XFER);
}
int sceKernelSendNotificationRequest(int n, void *p, size_t s, int b) {
    (void)n; (void)p; (void)s; (void)b; return 0;
}
// Compile the real WP1 session loop and replace only PS5-specific readers.
#define main unused_report_entry
#include "vendor/ps5/report/main.c"
#undef main
uint64_t g_base;
pid_t find_gta(void) { return 42; }
int game_active(pid_t pid) { return pid == g_pid; }
uint64_t eboot_base(pid_t pid) { (void)pid; return BASE; }
static int signatures(pid_t pid, uintptr_t a, void *data, size_t len) {
    if (pid != g_pid) return -1;
    if (a == BASE + GTAVI_RVA_SIG1 && len == sizeof build_sig1) memcpy(data, build_sig1, len);
    else if (a == BASE + GTAVI_RVA_SIG2 && len == sizeof build_sig2) memcpy(data, build_sig2, len);
    else return -1;
    return 0;
}
enum game_build game_verify(pid_t pid, uint64_t base) { return check_build(pid, base, signatures); }
void vm_refresh(void) {}
int radio_init(void) { return -1; }
int waves_init(void) { return -1; }
uint32_t radio_read(radio_msg *m, int nearby) { (void)m; (void)nearby; abort(); }
uint32_t waves_read(waves_msg *m, uint64_t us) { (void)m; (void)us; abort(); }
const waves_stats *waves_get_stats(void) { static waves_stats ws; return &ws; }
static int opened, capturing;
int audio_init(void) { assert(!opened); opened = 1; return 0; }
int audio_start(pid_t pid) { assert(opened && !capturing && pid == 42); capturing = 1; return 0; }
void audio_stop(void) { capturing = 0; }
void audio_close(void) { assert(opened && !capturing); opened = 0; }
const audio_stats *audio_get_stats(void) { static audio_stats as; return &as; }
static void check_lists(void) {
    uint32_t w[320];
    for (int pass = 0; pass < 3; pass++) for (int k = 0; k < 2; ++k) {
        uint64_t dst = pass == G6_REAL ? g_game[k] : k ? g_gen2 : g_gen;
        uint32_t *end = g6_draw(w, pass, k, dst, 0x100000, 0x200000, 1);
        assert(end <= w + (pass == G6_REAL ? 320 : 104));
        unsigned copied = 0, dispatch = 0;
        for (uint32_t *p = w; p < end;) {
            if (!*p) { ++p; continue; }
            unsigned len = 2 + ((*p >> 16) & 0x3fff);
            assert(p + len <= end);
            if (*p == 0xc0055000) {
                uint64_t to = p[4] | (uint64_t)p[5]<<32;
                if (p[6] > 8) { assert(to == g6_history(k) + copied); copied += p[6]; }
                else if (pass == G6_MID) assert(to == tail + G6_GATE && p[6] == 8);
                else assert(to == tail + (dispatch ? G6_DONE : G6_LATCH) + k * (dispatch ? 4 : 8));
            }
            if (*p == 0xc00c7600) {
                assert((p[8] | (uint64_t)p[9]<<32) == dst);
                assert(p[12] == G6_LATCH + 8*k && p[13] == (unsigned)(pass == G6_MID));
            }
            if (*p == 0xc0031500) { ++dispatch; assert(p[1] == G6_MAX_JOBS && p[4] == 0x8041); }
            p += len;
        }
        assert(dispatch == 1 && copied == (pass == G6_REAL ? G6_SURFACE_BYTES : 0));
    }
}
int main(int argc, char **argv) {
    assert(argc == 3);
    signal(SIGPIPE, SIG_IGN);
    assert(!strcmp(argv[1], SERVER_TXT));
    g_hdr = atoi(argv[2]);
    assert(game_verify(g_pid, 0) == GAME_UNKNOWN);
    assert(game_verify(g_pid, BASE + 4) == GAME_UNSUPPORTED);
    assert(game_verify(g_pid + 1, BASE) == GAME_UNKNOWN);
    assert(game_verify(g_pid, BASE) == GAME_VERIFIED);
    assert(!g6_reserved(g_pid));
    g6_budget = 1;
    assert(g6_alloc(8, 1) == 1);
    g_out_w = 2560;
    assert(g6_alloc(10, 1) == 1);
    g_out_w = 3840;
    g6_enabled = 0;
    assert(g6_alloc(10, 1) == 1);
    g6_enabled = 1;
    g_disp0.fmt = g_hdr ? 24 : 28;
    state = (struct mh_state){3, 10, 2, g_disp0.fmt, 0x200000000ull, g6_alloc(10, EXB.total)};
    tail = state.va + EXB.total;
    state.ex_order = 1;
    g6_prepare(g_pid, stderr, &state);
    assert(!g6_base);
    state.ex_order = 2;
    g6_prepare(g_pid, stderr, &state);
    assert(g6_base == tail);
    check_lists();
    g6_enabled = 0;
#ifdef G6_EMBEDDED
    // Two generations of job tables can share pixels after a lyric update.
    g6_tx.backing[0] = g6_tx.backing[1] = 1;
    g6_tx.set_id = 123;
    g6_tx.staged = g6_tx.animated = 1;
    assert(g6_free_pixels(&g6_tx, (unsigned[]){256, 513}) == 0);
#endif
    g6_set_output(5, g_pid);
    tick(1);
    assert(!g6_output() && g6_clear && memory[G6_POST/4] == g6_clear);
    g6_enabled = 1;
#ifdef G6_EMBEDDED
    assert(!g6_tx.staged && !g6_tx.animated && !g6_tx.set_id);
    assert(g6_free_pixels(&g6_tx, (unsigned[]){g6_clear, 513}) == 0);
    assert(g6_tx.backing[1] == 1);
    g6_tx.backing[2] = 0;
    assert(g6_free_pixels(&g6_tx, (unsigned[]){770, 513}) == 2);
#endif
    tick(2);
    assert(!g6_output());
    g6_prepare(g_pid, stderr, &state);
    assert(!g6_valid(&(g6_header){.count=49}));
    assert(!g6_valid(&(g6_header){.count=2,.index={2,2}}));
    assert(!g6_valid(&(g6_header){.count=1,.index={510}}));
    assert(!g6_valid(&(g6_header){.opacity=257}));
    unsigned done[] = {256, 513};
    assert(g6_free_bank(done) == 2);
#ifndef G6_EMBEDDED
    assert(g6_report_init());
    pthread_t th;
    assert(!pthread_create(&th, NULL, g6_report_thread, NULL));
#endif
    unsigned last = 0, k = 0;
    for (;;) {
        tick(now_us());
        if (g6_stopping()) {
#ifdef G6_EMBEDDED
            // The worker may have observed the marker just after g6_tick.
            tick(now_us());
            assert(!g6_output() && g6_clear && memory[G6_POST/4] == g6_clear);
            g6_shutdown();
#else
            pthread_join(th, NULL);
#endif
            assert(!opened && !capturing && lock_fd == -1 && !net_connected());
            puts("stopped");
            return 0;
        }
        unsigned post = memory[G6_POST/4];
        if (last != post) {
            unsigned b = post & 3, count = (post >> 2) & 63;
            assert(b < 3 && count <= G6_MAX_JOBS);
            // Decode from POST exactly as subs_blend_cs.ll does, independent of the uploader.
            unsigned joff = 65536 + b * 2048;
            const uint8_t *map = NULL;
#ifdef G6_EMBEDDED
            unsigned pixels = g6_tx.backing[b];
            unsigned id;
            const g6_picture *pic = g6_take(&id);
            assert(pic && id == g6_output() && now_us() >= pic->due);
            if (pic->animated) assert(memory[G6_CLOCK/4] != 0);
            if (pic->reuse) assert(pixels == g6_tx.last_pixels && pic->reuse == g6_tx.set_id);
            assert(count == pic->njobs);
            if (pic->scaled) {
                map = (const uint8_t *)memory + joff + count * 32;
                assert(!memcmp(map, pic->scale_map, 128));
                printf("scale %u %u ", pic->set_id, pic->reuse);
                for (unsigned i = 0; i < 128; ++i) printf("%02x", map[i]);
                putchar('\n');
            }
#else
            unsigned pixels = b;
#endif
            if (count) assert(table_off == joff && table_bytes == count * 32 + (map ? 128 : 0));
            table_bytes = 0;
            const ovl_job *j = (const void *)&memory[joff/4];
            for (unsigned i = 0; i < count; ++i) {
#ifdef G6_EMBEDDED
                ovl_job expected = pic->jobs[i];
                if (i < pic->h.count) {
                    expected.col_off += g6_pixels(pixels);
                    if (g_hdr) expected.alpha_off += g6_pixels(pixels);
                }
                assert(!memcmp(j+i, &expected, sizeof expected));
#endif
                if (j[i].k & OVL_EQ_EMPTY) {
                    assert(!j[i].col_off && !j[i].alpha_off && (j[i].k & 511) == 256);
                    continue;
                }
                assert(j[i].col_off == g6_pixels(pixels) + i * OVL_TILE_BYTES);
                assert(j[i].dst_off < G6_SURFACE_BYTES && (j[i].k & 511) == 256);
                assert((j[i].flags & OVL_JOB_HDR) == (unsigned)g_hdr);
                if (j[i].flags & OVL_JOB_MOVE) assert(j[i].clip && j[i].start_ms);
                if (g_hdr) assert(j[i].alpha_off == g6_pixels(pixels) + G6_CAPACITY * OVL_TILE_BYTES + i * OVL_TILE_TEXELS);
                if (map) {
                    assert(!!memchr(map, i + 1, 128) == OVL_IS_SCALE(j[i].flags));
                    if (OVL_IS_SCALE(j[i].flags)) assert(j[i].clip && (j[i].k >> 21) && ((j[i].k >> 15) & 63));
                } else if (g_hdr) assert(((uint8_t *)memory)[j[i].alpha_off] == 255);
                else assert(memory[j[i].col_off/4] == 0xff336699);
            }
            printf("post %u\n", count); fflush(stdout);
            last = post;
        }
        usleep(2000);
        memory[G6_DONE/4 + k] = post;
        k ^= 1;
    }
}
