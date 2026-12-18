/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* Menoli mihawk - injector: runs the frame generators (MihawkGen, Lossless, XRS) inside the game.
 * MODE=1 (snapshot): runs the network once and saves inputs, generated frame and last-block
 * flow/mask to /data/lpz/mh/ for comparison with a PC run.
 * MODE=2 (live): frame generation on screen; with AUTO it stays on until the game closes.
 * Log: /data/lpz/LPZ_LOG.txt (shared with the launcher and boot3). */
#include <signal.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <time.h>
#include <ps5/kernel.h>
#include "../shared/lpz_notify.h"
#include "state.h"
#include "../shared/vi_guard.h"   /* coexistence with VI-Patch (by Kuri - LPZ) */
static int game_gone(pid_t pid);
#define EH_GONE game_gone
#include "../shared/ehcave.h"    /* the blob lives at the end of the game's .eh_frame */
#include "../shared/power_state.h"   /* rest-mode notice */
static uint64_t g_blob_addr;
#define MH_BLOB_ADDR g_blob_addr
#include "pipe.h"
#include "blob_bin.h"
#include "blob_off.h"
#include "sub.h"        /* hooks on the game's command-list calls (vector copy, diagnostics) */
#include "sub_bin.h"
#include "sub_off.h"
#include "sub0_bin.h"
#include "sub0_off.h"
#include "font_bin.h"
#include "overlay_k.h"   /* FPS counter pass */
#include "overlay_k_1440.h"   /* same counter at 2/3 scale (overlay.comp -DOVS) */
#include "overlay_k_1080.h"   /* same counter at 1/2 scale */
#include "guard_k.h"     /* Guard pass */
#include "guard_k_1440.h" /* same Guard compiled for 2560x1440 output */
#include "guard_k_1080.h" /* same Guard compiled for 1920x1080 output */
#ifndef MODE
#define MODE 1
#endif
#define DUR 30
#ifndef NPASS_FOTO
#define NPASS_FOTO 99
#endif
_Static_assert(MP_OFF_STREAM == MH_OFF_STREAM, "stream");
extern const unsigned char WEIGHTS[];
extern const unsigned int WEIGHTS_LEN;

typedef struct { uint32_t app_id; uint64_t u1; uint32_t app_type; char title_id[10]; char u2[0x3c]; } app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);
#ifndef LPZ_VERSION
#define LPZ_VERSION "v1.2.1"
#endif
/* (RC18) diagnostic switch files of the dev console (/data/lpz/<name>): read only in test builds. A public build always runs as if
 * none of them exists (the default path), so it behaves the same on every console. */
#ifdef LPZ_TEST_CODE
#define dev_on(p) (access((p), F_OK) == 0)
#define dev_open(p) fopen((p), "r")
#else
#define dev_on(p) 0
#define dev_open(p) ((FILE *)0)   /* (RC21d) same for the test files that carry a value */
#endif
#ifdef LPZ_TEST_CODE   /* test build: shown to the tester as "TEST xxxx" */
#define LPZ_SHOWN "TEST " LPZ_TEST_CODE
#else
#define LPZ_SHOWN LPZ_VERSION
#endif
#include "tune_embed.h"   /* default XRS tune, written to /data/lpz/tune.txt at start */
#include "../boot3/fov.h"   /* FOV_K_OFF/FOV_M_OFF: k and mask inside the FOV routine (.eh_frame) */
static uint64_t g_fov_at;   /* FOV routine in .eh_frame (0 = none) */
static void notify(const char *msg) {
  char mv[300]; if (!strncmp(msg, "LPZ Framegen", 12)) { snprintf(mv, sizeof mv, "LPZ Framegen " LPZ_VERSION "%s", msg + 12); msg = mv; }   /* version in every notification */
  lpz_notify(msg);
}
/* Every copy to/from the game's memory (loop, menu, web page) first checks whether the process is
 * exiting, to avoid a kernel panic when the game closes. Uses sysctl (the start of kinfo_proc has the
 * same layout on every firmware), no kernel offsets. Once flagged, the pid is never touched again. */
#include <errno.h>
#ifndef P_WEXIT
#define P_WEXIT 0x02000   /* sys/proc.h: exiting */
#endif
#ifndef SZOMB
#define SZOMB 5           /* sys/proc.h: zombie */
#endif
#ifndef SSTOP
#define SSTOP 4           /* sys/proc.h: stopped or suspended */
#endif
#ifndef P_STOPPED
#define P_STOPPED (0x20000 | 0x40000 | 0x80000)   /* sys/proc.h: P_STOPPED_SIG | _TRACE | _SINGLE */
#endif
static pid_t g_gone_pid;
static int g_rest_stop;   /* exited because the console was going into rest mode */
static int g_game_paused, g_last_stat, g_self_stop; static long g_last_flag;   /* g_self_stop: the injector itself froze the game */
static void res_auto_tick(pid_t pid, FILE *f, int t, unsigned pul, double fol);   /* automatic resolution, defined below */
/* light diagnostic: render-size textures recorded by ext_scan (only with /data/lpz/diag_luz_on) */
static struct { uint64_t base; uint32_t fmt, sw, w, h, w6, w7, n; } g_lx[96]; static int g_nlx;
static void diag_luz(pid_t pid, FILE *f, int t);
/* 0 = running, 1 = stopped/suspended (rest mode: wait without touching), 2 = exiting or gone */
static int game_state(pid_t pid) {
  if (pid <= 0) return 0;
  static union { struct kinfo_proc ki; char raw[4096]; } u; size_t sz = sizeof u;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  if (sysctl(mib, 4, &u, &sz, NULL, 0)) return errno == ESRCH ? 2 : 0;   /* gone: exiting; any other error does not block */
  if (sz < __builtin_offsetof(struct kinfo_proc, ki_stat) + 1) return 0;
  g_last_stat = u.ki.ki_stat; g_last_flag = u.ki.ki_flag;
  if ((u.ki.ki_flag & P_WEXIT) || u.ki.ki_stat == SZOMB) return 2;
  if (u.ki.ki_stat == SSTOP || (u.ki.ki_flag & P_STOPPED)) return 1;
  return 0;
}
static int game_blocked(pid_t pid) {   /* -1 = do not touch now */
  if (pid == g_gone_pid) return 1;
  int st = game_state(pid);
  if (st == 2) { g_gone_pid = pid; return 1; }
  if (st == 1 && !g_self_stop) { g_game_paused = 1; return 1; }
  return 0;
}
static int lpz_copyin(pid_t pid, const void *b, intptr_t a, size_t n) {
  if (game_blocked(pid)) return -1;
  return kernel_proc_copyin(pid, b, a, n);
}
static int lpz_copyout(pid_t pid, intptr_t a, void *b, size_t n) {
  if (game_blocked(pid)) return -1;
  return kernel_proc_copyout(pid, a, b, n);
}
#define kernel_proc_copyin lpz_copyin
#define kernel_proc_copyout lpz_copyout
#define LPZ_HAS_LSG
#include "menu_logic.h"
#define WEB_IN_GAME 1
#include "web_menu.h"   /* the menu in a browser: http://<console IP>:7979 */
static pid_t g_web_pid;
static void web_before(void) {}
static void web_after(void) { settings_save(); apply_live(g_web_pid); ui_push(g_web_pid); }
/* "Report a problem": sends the log (/data/lpz/LPZ_LOG.txt) to the developer through ntfy.sh (plain HTTP
 * attachment), only when the player asks for it in the menu. Returns the report code (0 = failed). */
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
/* Report topic: only in official builds (report_topic.h is private, not in the repository; template in
 * report_topic.h.example). It is stored XOR-scrambled in the binary. Without the file, Report is disabled. */
#if __has_include("report_topic.h")
#include "report_topic.h"
#endif
#ifdef LPZ_REPORT_TOPIC
#define LPZ_HAS_REPORT 1
static const char *report_topic(void) {
  static char t[64]; static const volatile char key[] = "LPZ-ntfy-2026"; const char *src = LPZ_REPORT_TOPIC_X;   /* volatile: keeps the compiler from unscrambling at compile time */ size_t n = sizeof LPZ_REPORT_TOPIC_X - 1;
  for (size_t i = 0; i < n && i < sizeof t - 1; i++) t[i] = (char)(src[i] ^ key[i % (sizeof key - 1)]);
  t[n < sizeof t ? n : sizeof t - 1] = 0; return t;
}
#else
#define LPZ_HAS_REPORT 0
static const char *report_topic(void) { return ""; }
#endif
#ifndef LPZ_VERSION
#define LPZ_VERSION "v1.2.1"
#endif
/* Player ID: 6 random letters/digits drawn once and kept in /data/lpz/id.txt (unrelated to any account or
 * console ID). Shown in the menu; the report carries the same ID in its title. */
static void player_id_load(void) {
  FILE *i = fopen("/data/lpz/id.txt", "r"); char b[16] = {0};
  if (i) { if (fgets(b, sizeof b, i)) { int n = 0; while (n < 6 && ((b[n] >= 'A' && b[n] <= 'Z') || (b[n] >= '2' && b[n] <= '9'))) n++; if (n == 6) { memcpy(g_player_id, b, 6); g_player_id[6] = 0; fclose(i); return; } } fclose(i); }
  static const char AL[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   /* no I, O, 0, 1 */
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); uint64_t x = (uint64_t)ts.tv_sec * 1000000007ULL ^ (uint64_t)ts.tv_nsec * 2654435761ULL ^ (uint64_t)getpid() << 32;
  for (int n = 0; n < 6; n++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; g_player_id[n] = AL[x & 31]; }
  g_player_id[6] = 0;
  i = fopen("/data/lpz/id.txt", "w"); if (i) { fprintf(i, "%s\n", g_player_id); fclose(i); }
}
/* what the report summarises at the top (filled in during the session) */
static int g_hdr;
static struct { int hz, pauses, pad_rc, rate_rc, enforced, prev_end; } g_diag = {0, 0, -1, -1, 0, -1};
#include "../shared/lpz_logs.h"
#include "report_file.h"   /* (RC21d) LPZ_report.txt */
static unsigned send_report(FILE *f, const struct mh_state *st) {
  if (!g_network) { fprintf(f, "report: desligado (network=0 no config)\n"); return 0; }
  if (!LPZ_HAS_REPORT) { fprintf(f, "report: esta build nao envia (sem report_topic.h)\n"); return 0; }
  const char *body; size_t n = report_write(f, st, &body);   /* the same text goes to /data/lpz/logs/LPZ_report.txt */
  if (!n) return 0;
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
  unsigned code = ((unsigned)ts.tv_sec * 2654435761u ^ (unsigned)ts.tv_nsec) % 0xFFFFFu + 0x10000u;
  struct addrinfo hints, *ai = NULL; memset(&hints, 0, sizeof hints); hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo("ntfy.sh", "80", &hints, &ai) || !ai) { fprintf(f, "report: dns falhou\n"); return 0; }
  int sk = socket(AF_INET, SOCK_STREAM, 0); int ok = 0;
  if (sk >= 0 && !connect(sk, ai->ai_addr, ai->ai_addrlen)) {
    char hdr[512]; uint32_t fw = kernel_get_fw_version();
    int hl = snprintf(hdr, sizeof hdr, "PUT /%s HTTP/1.1\r\nHost: ntfy.sh\r\nFilename: LPZ_report_%05X.txt\r\n"
                      "Title: LPZ report %05X ID %s\r\nMessage: " LPZ_VERSION " " LPZ_SHOWN " fw %x.%02x hz %d hdr %d\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                      report_topic(), code, code, g_player_id, (fw >> 24) & 0xff, (fw >> 16) & 0xff, g_diag.hz, g_hdr, n);
    if (send(sk, hdr, hl, 0) == hl) { size_t sent = 0; while (sent < n) { ssize_t w = send(sk, body + sent, n - sent, 0); if (w <= 0) break; sent += (size_t)w; }
      char rsp[64] = {0}; recv(sk, rsp, sizeof rsp - 1, 0); ok = sent == n && !strncmp(rsp + 9, "200", 3);
      fprintf(f, "report %05X: enviado %zu bytes, resposta %.12s\n", code, sent, rsp); }
  } else fprintf(f, "report: conexao falhou\n");
  if (sk >= 0) close(sk); freeaddrinfo(ai);
  return ok ? code : 0;
}
/* the game is closing or already closed: no stop notice */
static int game_gone(pid_t pid) {
  static union { struct kinfo_proc ki; char raw[4096]; } u; size_t sz = sizeof u;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  if (sysctl(mib, 4, &u, &sz, NULL, 0)) return 1;
  if (sz < __builtin_offsetof(struct kinfo_proc, ki_stat) + 1) return 0;
  return (u.ki.ki_flag & P_WEXIT) || u.ki.ki_stat == SZOMB;
}
static pid_t find_game(void);
/* (RC25) nothing was hooked. If the game is closing that is why: no warning, the launcher waits for the next time it opens */
static int start_fail(pid_t pid, FILE *f) {
  int gone = game_gone(pid) || find_game() != pid;
  if (gone) fprintf(f, "o jogo estava fechando: sem aviso, espera abrir de novo\n");
  fclose(f); if (!gone) notify("LPZ: 60 FPS couldn't start. Restart the game to try again");
  return 1; }
static pid_t find_game(void) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0}; size_t sz = 0; pid_t found = -1;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0)) return -1;
  void *buf = malloc(sz); if (!buf || sysctl(mib, 4, buf, &sz, NULL, 0)) return -1;
  for (char *p = buf; p < (char *)buf + sz;) { struct kinfo_proc *ki = (struct kinfo_proc *)p; p += ki->ki_structsize;
    app_info_t ai; memset(&ai, 0, sizeof ai);
    if (!sceKernelGetAppInfo(ki->ki_pid, &ai) && !strcmp(ki->ki_comm, "eboot.bin") && strstr(ai.title_id, "38500")) { found = ki->ki_pid; break; } }
  free(buf); return found;
}
static intptr_t sym(pid_t pid, const char *lib, const char *name) {
  uint32_t h = 0; if (kernel_dynlib_handle(pid, lib, &h)) return 0; return kernel_dynlib_dlsym(pid, h, name);
}
#define BASE 0x400000
#ifdef LPZ_RES_TEST   /* test: MihawkGen up to 67% needs the MG pipe generated with LSFG_RES67=1 (2624x1472 buffers) */
#define MG_MAXW 2624u
#define MG_MAXH 1472u
#else
#define MG_MAXW 2304u
#define MG_MAXH 1312u
#endif
#define HOOK (BASE + 0x852213b)
static const uint8_t ORIG[5] = {0xe8, 0xd0, 0x70, 0xa4, 0x00};
static int write_code(pid_t pid, intptr_t addr, const void *buf, size_t len) {
  if (!kernel_proc_copyin(pid, buf, addr, len)) return 0;
  intptr_t pg = addr & ~0x3fffL; size_t n = ((addr + len + 0x3fff) & ~0x3fffL) - pg;
  int old = kernel_get_vmem_protection(pid, pg, n);
  if (kernel_mprotect(pid, pg, n, PROT_READ | PROT_WRITE | PROT_EXEC)) return -1;
  int rc = kernel_proc_copyin(pid, buf, addr, len);
  kernel_mprotect(pid, pg, n, old);
  return rc;
}

/* GFX10 descriptors */
static uint64_t g_va, g_game[2], g_gen;
                                   /* g_hdr (declared before send_report): the game runs in HDR (display format 24) */
static uint32_t g_disp_fmt = 56; /* display buffers: 56 = 8_8_8_8 (SDR, game format 28); 50 = 2_10_10_10 (HDR, format 24). g_gen: 3rd display buffer (boot3) */
static uint64_t img_addr(int i) { return g_va + MP_OFF_IMAGES + MP_IMAGES[i].off; }
static void tdesc(uint32_t *d, uint64_t addr, uint32_t w, uint32_t h, uint32_t layers, uint32_t fmt, uint32_t sw) {
  d[0] = (uint32_t)(addr >> 8);
  d[1] = ((uint32_t)(addr >> 40) & 0xff) | (fmt << 20) | (((w - 1) & 3u) << 30);
  d[2] = ((w - 1) >> 2) | ((h - 1) << 14) | 0x80000000u;     /* HEIGHT at bit 14 */
  d[3] = 0xfacu | (sw << 20) | ((layers > 1 ? 13u : 9u) << 28);
  d[4] = layers > 1 ? layers - 1 : 0; d[5] = 0x00400000u; d[6] = 0; d[7] = 0;   /* single mip level */
}
static void image_desc(uint32_t *d, int img, int k) {
  if (img == MP_GAME_PREV || img == MP_GAME_CUR) {             /* game display buffer: 4K, R_X */
    uint64_t a = img == MP_GAME_PREV ? g_game[1 - k] : g_game[k];
    tdesc(d, a, 3840, 2160, 1, g_disp_fmt, 27);
  } else if (img == MP_IMG_OUT) {                                /* 3rd display buffer (ours) */
    tdesc(d, g_gen, 3840, 2160, 1, g_disp_fmt, 27);
  } else {
    const struct mp_image *im = &MP_IMAGES[img];
    /* HDR: our colour images hold what the display buffers hold, so they are 10-bit too (same size; the
     * descriptor format decides). Snapshots stay 8-bit: they are read on a PC. */
    uint32_t fmt = im->fmt;
    if (g_hdr && fmt == 56 && img != MP_IMG_SNAP0 && img != MP_IMG_SNAP1) fmt = g_disp_fmt;
    tdesc(d, img_addr(img), im->w, im->h, im->layers, fmt, 0);
  }
}
/* table of one pass: S = 0x60 (T# at +0, S# at +0x50), I = 0x20, B = 0x10 */
static uint32_t build_table(uint32_t *t, const struct mp_pass *p, int k) {
  uint32_t at = 0;
  for (int i = 0; i < p->nbind; i++) {
    uint32_t *d = t + at / 4;
    if (p->type[i] == 'S') {
      image_desc(d, p->img[i], k);
      d[20] = 0x92u; d[21] = 0x00fff000u; d[22] = 0x09500000u; d[23] = 0;      /* linear sampler, clamp */
      at += 0x60;
    } else if (p->type[i] == 'I') {
      image_desc(d, p->img[i], k); at += 0x20;
    } else {
      int ui = p->img[i] == MP_UI_BIND;
      uint64_t w = g_va + (ui ? MP_OFF_UI : MP_OFF_WEIGHTS);
      d[0] = (uint32_t)w; d[1] = (uint32_t)(w >> 32) & 0xffff; d[2] = ui ? 4096 + FONT_LEN : MP_WEIGHTS_BYTES; d[3] = 0x31016facu;
      at += 0x10;
    }
  }
  return at;
}
/* PM4 */
static uint32_t *sh(uint32_t *at, uint32_t reg, int n, const uint32_t *v) {
  at[0] = 0xc0007600u | ((uint32_t)n << 16); at[1] = (reg - 0xb000u) / 4u;
  for (int i = 0; i < n; i++) at[2 + i] = v[i];
  return at + 2 + n;
}
/* Wait for everything before to finish: RELEASE_MEM (flush) writes val, WAIT_REG_MEM waits for val.
 * Values increase along the list (0x1000, 0x1001...), so an old value never satisfies the wait,
 * not even from one frame to the next. */
static uint32_t *barrier(uint32_t *at, uint64_t mk, uint32_t val) {
  at[0] = 0xc0000000u | (6u << 16) | (0x49u << 8); at[1] = (0x30cu << 12) | (5u << 8) | 20u;
  at[2] = 0x20000000u; at[3] = (uint32_t)mk; at[4] = (uint32_t)(mk >> 32); at[5] = val; at[6] = 0; at[7] = 0; at += 8;
  at[0] = 0xc0053c00u; at[1] = 3u | (1u << 4); at[2] = (uint32_t)mk; at[3] = (uint32_t)(mk >> 32); at[4] = val; at[5] = 0xffffffffu; at[6] = 4;
  return at + 7;
}
static uint32_t *g_push_at;   /* where the push constants of the last pass were written */
static uint32_t *emit_pass(uint32_t *at, int pi, uint64_t table, uint64_t mk, uint32_t val) {
  const struct mp_pass *p = &MP_PASSES[pi];
  const struct mp_kernel *kk = &MP_KERNELS[p->k];
  uint64_t cva = g_va + MP_OFF_CODE + kk->off;
  uint32_t v[16];
  v[0] = 8; v[1] = 8; v[2] = kk->nz;                    at = sh(at, 0xb81c, 3, v);
  v[0] = (uint32_t)(cva >> 8); v[1] = (uint32_t)(cva >> 40); at = sh(at, 0xb830, 2, v);
  v[0] = kk->rsrc1; v[1] = kk->rsrc2;                  at = sh(at, 0xb848, 2, v);
  v[0] = 0; v[1] = 0; v[2] = (uint32_t)table;
  uint32_t n = 3;
  if (p->mode == 1) {                                             /* capture: push constant = address of the copy */
    int first = 0; while (MP_PASSES[first].mode != 1) first++;
    int which = pi == first ? 0 : 1;
    uint64_t a = img_addr(which ? MP_IMG_SNAP1 : MP_IMG_SNAP0);
    v[n++] = (uint32_t)a; v[n++] = (uint32_t)(a >> 32);
  } else {
    for (int i = 0; i < p->npush; i++) v[n++] = p->push[i];
  }
  g_push_at = at + 2 + 3;
  at = sh(at, 0xb900, (int)n, v);
  at[0] = 0xc0000000u | (3u << 16) | (0x15u << 8);
  at[1] = p->gx; at[2] = p->gy; at[3] = 1; at[4] = 0x1u | 0x40u | 0x8000u; at += 5;
  at[0] = 0xc0000000u | (0x46u << 8); at[1] = 0x407u; at += 2;
  return barrier(at, mk, val);
}
/* List for one frame: k = index of the current buffer; foto = capture passes instead of the copy. */
static uint32_t g_ov_off[2][3], g_ov_solo[2], g_rc_off[2];
static uint32_t build_stream(uint32_t *w, int k, int foto, int solo) {
  int ovj = 0;
  uint64_t mk = g_va + MP_OFF_MARK;
  uint32_t *at = w, v[4];
  uint32_t val = 0x1000;
  at = barrier(at, mk, val++);                                     /* wait for the game's frame */
  v[0] = 0; v[1] = 0; v[2] = 0;                         at = sh(at, 0xb810, 3, v);
  v[0] = 0;                                             at = sh(at, 0xb854, 1, v);
  v[0] = 0;                                             at = sh(at, 0xb8a0, 1, v);
  v[0] = 0xffffffffu; v[1] = 0xffffffffu;               at = sh(at, 0xb858, 2, v);
  v[0] = 0; v[1] = 0;                                   at = sh(at, 0xb864, 2, v);
  v[0] = 0; v[1] = 0; v[2] = 0; v[3] = 0;               at = sh(at, 0xb890, 4, v);
#ifdef ORDER
  static const int order[] = {ORDER};
  for (unsigned oi = 0; oi < (foto ? sizeof order / sizeof order[0] : (unsigned)MP_NPASSES); oi++) {
    int i = foto ? order[oi] : (int)oi;
#else
  for (int i = 0; i < MP_NPASSES; i++) {
#endif
    const struct mp_pass *p = &MP_PASSES[i];
    if (solo != (p->mode == 4)) continue;     /* mode 4: "game only" list (frame generation off) */
    if (p->mode == 1 && !foto) continue;
    if (p->mode == 2 && foto) continue;
#ifndef ORDER
    if (p->mode == 3) continue;
#endif
    uint64_t table = g_va + MP_OFF_TABLES + (uint64_t)k * 0x10000 + (uint64_t)i * 0x300;
    if (foto && i >= NPASS_FOTO && p->mode == 0) continue;
    if (!foto && p->mode == 3) continue;     /* debug: first passes only */
    at = emit_pass(at, i, table, mk, 0x1000 + 1 + (uint32_t)i);
    if (p->k == MP_OVERLAY_K && solo) g_ov_solo[k] = (uint32_t)(g_push_at - w);
    else if (p->k == MP_OVERLAY_K && !foto && ovj < 3) g_ov_off[k][ovj++] = (uint32_t)(g_push_at - w);
    if (p->k == MP_RCAS_K && !foto && !solo) g_rc_off[k] = (uint32_t)(g_push_at - w);
  }
  if (foto) {                                                      /* end marker for the injector */
    uint64_t m2 = mk + 64;
    at[0] = 0xc0000000u | (6u << 16) | (0x49u << 8); at[1] = (0x30cu << 12) | (5u << 8) | 20u;
    at[2] = 0x20000000u; at[3] = (uint32_t)m2; at[4] = (uint32_t)(m2 >> 32); at[5] = MH_DONE_VALUE; at[6] = 0; at[7] = 0; at += 8;
  }
  return (uint32_t)(at - w);
}
/* Upload through the staging area: copyin to the shared memory, the routine in the game copies to the GPU. */
static uint64_t g_stg; static uint32_t g_seq;
static int lp_out_1440(void), lp_out_1080(void), lp_out_small(void);   /* lsfg_build.h */
/* The routine has stopped (stop request, display changed or memory released): nothing else goes to its
 * va/stg, which may already have been returned to the system and reused by the game. */
static int fg_stopped(pid_t pid) {
  int32_t sr[2] = {0, 0}; uint32_t tr = 0;
  if (kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, stage), sr, sizeof sr) ||
      kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, disp_trip), &tr, 4)) return 1;
  return sr[0] == 9 || sr[1] || tr;
}
static int g_atlas_ok;   /* atlas on the GPU (the small menu overwrites it when opened) */
static int upload(pid_t pid, uint64_t va, const void *src, uint64_t len, FILE *f, const char *what) {
  uint64_t off = va - g_va, done = 0; int rc = 0;
  if (fg_stopped(pid)) { fprintf(f, "envio de %s cancelado: a frame gen ja parou (0040)\n", what ? what : "lista"); return -1; }
  while (done < len && !rc) {
    uint64_t n = len - done < MH_STG_XFER ? len - done : MH_STG_XFER, n8 = (n + 7) & ~7ULL;   /* the end of the area belongs to the list hook */
    if (kernel_proc_copyin(pid, (const uint8_t *)src + done, g_stg, n)) {   /* (RC16) "constantes rc=-1" on the Lossless sync swap: say why, then retry once
       * from a static copy of the data and the staging address read again from the state page */
      static uint8_t bounce[MH_STG_XFER]; int32_t st[2] = {0, 0}; uint32_t tr = 0; uint64_t stg2 = 0;
      kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, stage), st, sizeof st);
      kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, disp_trip), &tr, 4);
      kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, stg), &stg2, 8);
      fprintf(f, "envio %s: copia para a area de passagem falhou (origem %p +%lu, %lu bytes, stg %#lx / estado %#lx, stage=%d parar=%d tela=%u)\n", what ? what : "lista",
              src, (unsigned long)done, (unsigned long)n, (unsigned long)g_stg, (unsigned long)stg2, st[0], st[1], tr);
      if (stg2 && !st[1] && !tr) { memcpy(bounce, (const uint8_t *)src + done, n); if (stg2 != g_stg) g_stg = stg2;
        if (!kernel_proc_copyin(pid, bounce, g_stg, n)) fprintf(f, "envio %s: segunda tentativa ok\n", what ? what : "lista"); else { rc = -1; break; } }
      else { rc = -1; break; } }
    uint64_t req[2] = {off + done, n8}; uint32_t seq = ++g_seq;
    kernel_proc_copyin(pid, req, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, copy_off), 16);
    kernel_proc_copyin(pid, &seq, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, copy_seq), 4);
    int w = 0; uint32_t d = 0;
    for (; w < 1000; w++) { usleep(2000); kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, copy_done), &d, 4); if (d == seq) break; }   /* 2 ms */
    if (d != seq) rc = -2;
    if (d != seq && lp_out_small()) {   /* no frame ran the copy in 2 s (the game stalled): cancel the request, otherwise a late copy would
 * put the data of the NEXT upload at this address (from thegl0w) */
      uint32_t dn = 0; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, copy_done), &dn, 4);
      kernel_proc_copyin(pid, &dn, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, copy_seq), 4); g_seq = dn;
    }
    done += n;
  }
  if (what || rc) fprintf(f, "envio %-8s %8lu bytes -> %#lx rc=%d\n", what ? what : "lista", len, va, rc);   /* lists: only log errors */
  return rc;
}
static void dump(pid_t pid, uint64_t va, uint64_t len, const char *path) {
  uint8_t *b = malloc(len); if (!b) return;
  if (!kernel_proc_copyout(pid, va, b, len)) { FILE *o = fopen(path, "wb"); if (o) { fwrite(b, 1, len, o); fclose(o); } }
  free(b);
}

#ifdef LPZ_G6
#include "../g6/render.h"
#endif
#include "lsfg_build.h"
/* List hook: replaces game GOT entries with sub.c (code in executable padding, data at the end of the staging area). */
static uint64_t g_sub_orig, g_sub_stg, g_sub_vec, g_sub_code; static int g_sub_rc = 1;
static uint64_t g_sub_lo, g_sub_hi;   /* (80) readable range of the game's lists: same process, kept across pipe switches */
/* (RC24) tune "gancho" (live): 1 = the hook that writes nothing per call (default), 0 = the RC22 one, 2 = the game's own function
 * back in the GOT and no copy (diagnosis: XRS on the game's vectors, the gate drops the frames with garbage), 3 = hook 1 doing all of
 * its work except the copy itself (2 against 3 = CPU of the hook, 3 against 1 = the copy on the GPU). */
static float tune_num(const char *key, float def); static uint64_t mono_ms(void); static double g_tsc_mhz;
static int g_gancho = 1, g_flt_bad;
/* (RC25b) sub.c has two images (SUB = hooks 1..3, SUB0 = the RC22 hook, tune gancho 0): one per game session, chosen when the code goes in. */
static int g_sub_im = 1, g_sub_fail;   /* image in the game; 1 = the copy could not be installed, 2 = no room for the copied image in this pipe (the veil does not wait for it) */
static int gancho_want(void) { float gf = tune_num("gancho", 1.0f); return gf < 0.5f ? 0 : gf < 1.5f ? 1 : gf < 2.5f ? 2 : 3; }
#define SUBW(m, v) kernel_proc_copyin(pid, &(v), g_sub_stg + MH_SUB_DATA + __builtin_offsetof(struct sub_area, m), sizeof(v))
#define SUBR(m, v) kernel_proc_copyout(pid, g_sub_stg + MH_SUB_DATA + __builtin_offsetof(struct sub_area, m), &(v), sizeof(v))
static uint64_t sub_entry(int g) { return g == 2 ? g_sub_orig : g_sub_code + (g ? SUB_NEW_OFF : SUB0_SHR_OFF); }
/* cost sample: 8 game frames every 10 s, with sub_meas in front of the hook in use (sub.c) */
static int g_sm, g_sm_new, g_sm_fr; static uint64_t g_sm_next, g_sm_t, g_sm_c0; static struct sub_slot g_sm_s[32];
static double g_cpf = -1, g_hus = -1; static int g_cpf_seq;   /* calls per frame of the last sample (pause marking) */
static void sub_meas_stop(pid_t pid, int rep) {
  if (!g_sm) return;
  uint64_t e = sub_entry(g_gancho), fn = g_sub_orig; write_code(pid, MH_SHR_GOT, &e, 8);
  if (g_sm == 2) { SUBW(q.fn, fn); SUBW(shr_fn, fn); if (rep && !SUBR(slot, g_sm_s)) g_sm_new = 1; }
  g_sm = 0; }
static void sub_meas_fast(pid_t pid) {
  if (g_sub_rc != 0 || !g_sub_stg || g_gancho == 2 || !g_sub_im) return;   /* the old image has no cost sample */
  uint64_t now = mono_ms(), c = 0; if (!g_sm && now < g_sm_next) return;
  if (kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, calls), &c, 8)) return;
  if (!g_sm) { g_sm = 1; g_sm_t = now; g_sm_c0 = c; g_sm_next = now + 10000; return; }
  if (now - g_sm_t > 2000) { sub_meas_stop(pid, 0); return; }   /* no frames: loading */
  if (g_sm == 1) { if (c == g_sm_c0) return;   /* starts and ends right after a flip */
    static const struct sub_slot z[32]; uint64_t so = g_sub_code + SUB_ORG_OFF, e = g_sub_code + SUB_MEAS_OFF; struct { uint64_t target, real; } m = {sub_entry(g_gancho), g_sub_orig};
    SUBW(slot, z); SUBW(m, m); SUBW(q.fn, so); SUBW(shr_fn, so); g_sm = 2; g_sm_c0 = c; write_code(pid, MH_SHR_GOT, &e, 8); return; }
  if (c - g_sm_c0 >= 8) { g_sm_fr = (int)(c - g_sm_c0); sub_meas_stop(pid, 1); } }
static void sub_meas_log(FILE *f, int t) {
  if (!g_sm_new || g_tsc_mhz <= 0 || !g_sm_fr) return;
  g_sm_new = 0; uint64_t ca = 0, mxc = 0, n = 0; int th = 0; double us = 0, org = 0;
  for (int i = 0; i < 32; i++) { struct sub_slot *e = &g_sm_s[i]; if (!e->calls) continue;
    th++; ca += e->calls; if (e->calls > mxc) mxc = e->calls; if (!e->n) continue;
    double h = ((double)e->tot - (double)e->org - 2.0 * (double)e->ovh) / (double)e->n; if (h < 0) h = 0;
    us += h * (double)e->calls / g_tsc_mhz; org += (double)e->org; n += e->n; }
  if (!ca || !n) return;
  g_cpf = (double)ca / g_sm_fr; g_cpf_seq++;
  g_hus = us / g_sm_fr;
  fprintf(f, "t=%d gancho %d: %.0f chamadas/quadro em %d fios (o mais cheio %.0f%%), nosso codigo %.0f us/quadro somando os fios (%.0f ns por chamada), funcao do jogo %.0f ns por chamada (%lu amostras em %d quadros)\n",
          t, g_gancho, g_cpf, th, 100.0 * (double)mxc / (double)ca, us / g_sm_fr, us * 1000.0 / (double)ca, org / (double)n / g_tsc_mhz * 1000.0, (unsigned long)n, g_sm_fr); }
/* Code of sub.c (one image per game session), 0 = not installed. First choice: the zeroed padding of the game's read-only segment after
 * the blob, from the END backwards. (RC25b) The real room there is smaller than the segment's end suggests: on the console 33 of its 97
 * blocks are in use and the last free run is 0xa2cb240..0xa2cc000 (3520 bytes), so an image has to fit SUB_ROOM or the build fails.
 * Second choice, when the padding is taken: the rest of our .eh_frame cave (shared/ehcave.h: +0x500..+0x1900, where the blob lived up to
 * v1.3.6), only with every page proven executable. */
#define SUB_ROOM 3424u   /* 3520 - 64 of margin - 32 of the offset below */
#define SUB_EH_OFF 0x500u
_Static_assert(sizeof SUB <= SUB_ROOM && sizeof SUB0 <= SUB_ROOM, "sub.c does not fit the real free run of the padding");
_Static_assert(SUB_EH_OFF >= EH_FOV_OFF + EH_FOV_MAX && SUB_EH_OFF + SUB_ROOM <= EH_SPAN, "sub.c does not fit the rest of the eh_frame cave");
static const uint8_t *sub_im(int i, size_t *len) { *len = i ? sizeof SUB : sizeof SUB0; return i ? SUB : SUB0; }
static int sub_code_same(pid_t pid, uint64_t at, const uint8_t *im, size_t len) { static uint8_t ck[SUB_ROOM]; return !kernel_proc_copyout(pid, at, ck, len) && !memcmp(ck, im, len); }
static uint64_t sub_code_put(pid_t pid, FILE *f) {
  static int bad; if (bad) return 0;
  size_t len; const uint8_t *im = sub_im(g_sub_im, &len); uint64_t code = 0, eh = 0;
  if (g_sub_code && sub_code_same(pid, g_sub_code, im, len)) return g_sub_code;
  if (!g_sub_code) { g_sub_im = gancho_want() != 0; im = sub_im(g_sub_im, &len); }
  static uint8_t pad[0x3200]; uint64_t p0 = (PAD_VA + sizeof BLOB + 63) & ~63ULL, n = PAD_END - p0; int have = 0;
  if (n > sizeof pad) n = sizeof pad;
  if (kernel_proc_copyout(pid, p0, pad, n)) fprintf(f, "envio: leitura do enchimento falhou\n");
  else {
    for (int k = 0; k < 2 && !have; k++) { int i = k ? !g_sub_im : g_sub_im; size_t l; const uint8_t *m = sub_im(i, &l);   /* ours from an earlier start in this same game session, either image */
      for (uint64_t o = 0; o + l <= n; o += 32) if (!memcmp(pad + o, m, l)) { code = p0 + o; have = 1; g_sub_im = i; im = m; len = l; break; } }
    for (int64_t o = (int64_t)((n - len - 64) & ~63ULL); o >= 0 && !code; o -= 64) {
      uint64_t k = 0; while (k < len + 64 && !pad[o + k]) k++;
      if (k == len + 64) code = p0 + o + 32; }
    int nzb = 0; for (uint64_t o = 0; o < n; o += 64) { int z = 1; for (int q = 0; q < 64 && o + q < n; q++) if (pad[o + q]) { z = 0; break; } if (!z) nzb++; }
    fprintf(f, "envio: enchimento %#lx..%#lx: %d blocos de 64 com dados; codigo %d de %u bytes, vaga %#lx%s\n", p0, p0 + n, nzb, g_sub_im, (unsigned)len, code, have ? " (ja estava)" : ""); }
  if (code && !have) { int wr = write_code(pid, code, im, len);
    if (wr || !sub_code_same(pid, code, im, len)) { fprintf(f, "envio: codigo nao gravado em %#lx (rc=%d)\n", code, wr); code = 0; } }
  if (!code && (eh = eh_cave_base(pid, f)) && !eh_make_exec(pid, eh, EH_TRIES, f)) {
    int wr = eh_write(pid, eh + SUB_EH_OFF, im, len); fprintf(f, "envio: sem vaga no enchimento, codigo na cova do .eh_frame %#lx rc=%d\n", eh + SUB_EH_OFF, wr);
    if (!wr) code = eh + SUB_EH_OFF; }
  if (!code) { bad = 1; fprintf(f, "envio: nenhum lugar para o codigo (%u bytes)\n", (unsigned)len); return 0; }
  g_sub_code = code; return code; }
/* (RC24) rhythm routines (sub.c rit_pad / rit_flip): the anti-lag and what each stage takes. tune "antilag" (live): us fixed
 * (0..10000) or -1 = automatic, up to 5 ms (default). As before only with the XRS engine and Latency reduction On. */
static uint64_t g_rit_stg; static uint32_t g_rit_i; static struct rit g_rit;
static struct { double al, lper, lcpu, fcpu, over, w; unsigned n, np, nc, nf, nw; uint32_t cuts0, ups0, fast0; } g_rt;
static double g_r_al = -1, g_r_fast; static float g_piso = 32500; static uint64_t g_min_ticks;   /* tune "piso" (live): us between two releases of the game (32500 = default), 0 = none, -1 = automatic (28000 while the queue is low) */
/* GPU queue: 10 frames every 10 s the blob also writes the GPU clock before our wait (ts_pre). a = the game's work done -> our list
 * starts (our wait at the head), b = our list, c = our list done -> the game's next frame done on the GPU. */
static int g_gf, g_gf_n, g_gf_nc; static uint64_t g_gf_next, g_gf_t, g_gf_l0, g_gf_le, g_gf_ls; static double g_gf_a, g_gf_b, g_gf_c;
static void gf_stop(pid_t pid) { uint64_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ts_pre), 8); g_gf = 0; }
static void gpu_fila_fast(pid_t pid, struct mh_state *s) {
  uint64_t now = mono_ms(), v[5], at = s->va + g_lp->off_mark + 0x200; if (g_sm || (!g_gf && now < g_gf_next)) return;
  if (!g_gf) { uint64_t z = 0, p = at + 0x20; if (!g_gf_next) { g_gf_next = now + 5000; return; } g_gf_next = now + 10000; g_gf_t = now; g_gf_l0 = g_gf_le = g_gf_ls = 0;
    kernel_proc_copyin(pid, &z, p, 8); kernel_proc_copyin(pid, &p, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ts_pre), 8); g_gf = 1; return; }
  if (now - g_gf_t > 400) { gf_stop(pid); return; }
  if (kernel_proc_copyout(pid, at, v, sizeof v)) return;
  if (v[2] <= v[0] || !v[4] || v[4] > v[0] || v[0] == g_gf_l0) return;   /* only a frame whose three marks are complete */
  if (v[0] - v[4] < 5000000u && v[2] - v[0] < 5000000u) { g_gf_n++; g_gf_a += (double)(v[0] - v[4]) / 1e5; g_gf_b += (double)(v[2] - v[0]) / 1e5;
    if (g_gf_le && v[4] > g_gf_le && v[0] - g_gf_ls < 4500000u) { g_gf_nc++; g_gf_c += (double)(v[4] - g_gf_le) / 1e5; } }
  g_gf_l0 = g_gf_ls = v[0]; g_gf_le = v[2]; }
static void rit_off(pid_t pid) { gf_stop(pid); uint64_t z[2] = {0, 0}; kernel_proc_copyin(pid, z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fn_rpad), 16); kernel_proc_copyin(pid, z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, al_us), 4); g_rit_stg = 0; }
static void rit_tick(pid_t pid, FILE *f, struct mh_state *s, int t) {
  if (s->stage != 5 || s->req_stop || !s->stg || g_tsc_mhz <= 0) return;
  uint64_t A = s->stg + MH_RIT_DATA; static float a_prev = -2; static uint32_t lim_prev = ~0u;
  float a = tune_num("antilag", -1.0f); if (a > 10000) a = 10000;
  struct { uint32_t al_max; int32_t aut; } c = {g_set.modo == 8 && g_set.fila != 3 ? (a < 0 ? 5000u : (uint32_t)a) : 0u, a < 0};
  float ps = tune_num("piso", 32500.0f); if (ps > 33300) ps = 33300;
  static int npiso = -1; if (npiso < 0) npiso = !s->fn_usleep || dev_on("/data/lpz/sem_piso");
  if (npiso) ps = 0;
  struct { uint64_t full, fast; } fl = {(uint64_t)((ps < 0 ? 32500.0 : (double)ps) * g_tsc_mhz), ps < 0 ? (uint64_t)(28000.0 * g_tsc_mhz) : 0};
  if (ps != g_piso) { g_piso = ps; fprintf(f, "t=%d piso por quadro do jogo: %.0f us%s\n", t, ps, ps < 0 ? " (automatico: 28000 com a fila baixa)" : ""); }
  g_min_ticks = fl.full;
  if (g_rit_stg != s->stg) {
    uint64_t code = sub_code_put(pid, f);
    if (!code) {   /* (RC25b) never without a value: the fixed anti-lag of RC23, slept by the pad hook itself (the game's usleep in fn_rpad) */
      uint32_t al = s->fn_usleep && g_set.fg ? c.al_max : 0; static uint32_t w = ~0u;
      if (al != w) { w = al; fprintf(f, "t=%d anti-lag: rotina nao instalada, fixo em %u us pelo gancho do controle\n", t, al); }
      uint64_t us = al, fn = al ? (uint64_t)s->fn_usleep : 0;
      if (s->al_us != al || s->fn_rpad != fn) { if (al) kernel_proc_copyin(pid, &us, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, rpad_arg), 8);
        kernel_proc_copyin(pid, &fn, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fn_rpad), 8); kernel_proc_copyin(pid, &al, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, al_us), 4); }
      g_r_al = al / 1000.0; return; }
    static uint64_t fc; if (!fc) fc = (uint64_t)sym(pid, "libkernel.sprx", "clock_gettime");
    memset(&g_rit, 0, sizeof g_rit); g_rit.magic = RIT_MAGIC; g_rit.fn_clock = fc; g_rit.t_ms = (uint32_t)(g_tsc_mhz * 1000.0); g_rit.need = g_rit.hold = 150; g_rit.p_slept = s->al_slept; g_rit.al_max = c.al_max; g_rit.aut = c.aut; g_rit.fl_full = fl.full; g_rit.fl_fast = fl.fast;
    if (kernel_proc_copyin(pid, &g_rit, A, sizeof g_rit)) return;
    uint64_t fn[2] = {code + (g_sub_im ? SUB_RPAD_OFF : SUB0_RPAD_OFF), code + (g_sub_im ? SUB_RFLIP_OFF : SUB0_RFLIP_OFF)}, me = MH_STATE_ADDR; kernel_proc_copyin(pid, &me, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, rpad_arg), 8); kernel_proc_copyin(pid, fn, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fn_rpad), 16);
    g_rit_stg = s->stg; g_rit_i = 0; memset(&g_rt, 0, sizeof g_rt); fprintf(f, "t=%d anti-lag: rotina no jogo (relogio de CPU %s)\n", t, fc ? "ok" : "ausente"); }
  else if (c.al_max != g_rit.al_max || c.aut != g_rit.aut) kernel_proc_copyin(pid, &c, A + __builtin_offsetof(struct rit, al_max), 8);
  if (fl.full != g_rit.fl_full || fl.fast != g_rit.fl_fast) kernel_proc_copyin(pid, &fl, A + __builtin_offsetof(struct rit, fl_full), 16);
  if (a != a_prev || c.al_max != lim_prev) { if (c.aut) fprintf(f, "t=%d anti-lag: automatico, ate %u us antes de ler o controle\n", t, c.al_max); else fprintf(f, "t=%d anti-lag: %u us antes de ler o controle (fixo)\n", t, c.al_max); a_prev = a; lim_prev = c.al_max; }
  if (kernel_proc_copyout(pid, A, &g_rit, sizeof g_rit)) return;
  uint32_t n = g_rit.i - g_rit_i; if (n > 60) n = 60;
  for (uint32_t k = g_rit.i - n; k != g_rit.i; k++) { const struct rit_fr *q = &g_rit.fr[k & 63]; if (!q->dt || q->dt > 200000) continue;
    g_rt.n++; g_rt.al += q->al; if (q->lper && q->lper < 200000) { g_rt.np++; g_rt.lper += q->lper; } if (q->lcpu && q->lcpu < 200000) { g_rt.nc++; g_rt.lcpu += q->lcpu; }
    if (q->fcpu && q->fcpu < 200000) { g_rt.nf++; g_rt.fcpu += q->fcpu; } if (q->wait) { g_rt.nw++; g_rt.over += q->over; g_rt.w += q->wait; } }
  g_rit_i = g_rit.i;
  if (t % 30 == 0 && g_rt.n) { g_r_al = g_rt.al / g_rt.n / 1000.0; g_r_fast = 100.0 * (double)(g_rit.nfast - g_rt.fast0) / g_rt.n;
    fprintf(f, "t=%d anti-lag %s: media %.2f ms por quadro (limite %.1f), zerou %u vez(es), subiu %u | fio da logica: periodo %.2f ms, CPU %.2f ms | fio da troca: CPU %.2f ms | passo de 500 us do limitador: passou %.0f us do pedido (%u quadros)\n", t, g_rit.aut ? "automatico" : "fixo",
            g_rt.al / g_rt.n / 1000.0, g_rit.al_max / 1000.0, g_rit.cuts - g_rt.cuts0, g_rit.ups - g_rt.ups0, g_rt.np ? g_rt.lper / g_rt.np / 1000.0 : -1.0, g_rt.nc ? g_rt.lcpu / g_rt.nc / 1000.0 : -1.0,
            g_rt.nf ? g_rt.fcpu / g_rt.nf / 1000.0 : -1.0, g_rt.w > 0 ? g_rt.over / (g_rt.w / 500.0) : -1.0, g_rt.n);
    memset(&g_rt, 0, sizeof g_rt); g_rt.cuts0 = g_rit.cuts; g_rt.ups0 = g_rit.ups; g_rt.fast0 = g_rit.nfast; } }
static void sub_install1(pid_t pid, FILE *f, uint64_t stg, uint64_t fn_submit) {
  if (!stg || !g_ext_addr[0]) return;
  uint64_t A = stg + MH_SUB_DATA;
  if (g_sub_rc == 0) {   /* already installed: just follow texture changes */
    if (g_sub_vec != g_ext_addr[0]) { uint32_t v[4] = {(uint32_t)(g_ext_addr[0] >> 8), (uint32_t)g_ext_addr[0], (uint32_t)(g_ext_addr[0] >> 32), 0};
      kernel_proc_copyin(pid, v, A + __builtin_offsetof(struct sub_area, vec_w0), 12);
      uint32_t q[3] = {v[1], v[2], v[0]}; kernel_proc_copyin(pid, q, A + __builtin_offsetof(struct sub_area, q.vb_lo), 12); g_sub_vec = g_ext_addr[0]; fprintf(f, "envio: vetores agora em %#lx\n", g_sub_vec); }
    return; }
  if (g_sub_rc != 1) return;
  /* (RC2) installed by default: without the copy the XRS reads the game's vectors while the game rewrites them (testers without
   * the old trigger file /data/lpz/envio_on: "COM LIXO - meio sem vetor (copia)", static on screen). /data/lpz/envio_off = diagnosis only. */
  if (dev_on("/data/lpz/envio_off")) { fprintf(f, "envio: copia dos vetores DESLIGADA (arquivo /data/lpz/envio_off)\n"); g_sub_rc = -1; g_sub_fail = 1; return; }
  fprintf(f, "envio: copia dos vetores ligada por padrao (para desligar: /data/lpz/envio_off)\n");
  g_sub_rc = -1;
  uint64_t cur = kernel_proc_getlong(pid, MH_SUBMIT_GOT);
  if (!cur || cur != fn_submit) { fprintf(f, "envio: GOT %#lx nao aponta para o sceAgcDriverSubmitDcb (%#lx): sem gancho\n", cur, fn_submit); return; }
  /* mprotect to executable is refused for anonymous memory, so the code goes into the zeroed padding of
   * the game's read-only segment, after the blob (same executable page, PAD_VA..PAD_END); the data stays in stg. */
  uint64_t code = sub_code_put(pid, f); if (!code) return;
  if (g_gancho != 2 && (g_gancho != 0) != g_sub_im) { fprintf(f, "envio: o codigo desta sessao do jogo tem o gancho %d (pedido %d)\n", g_sub_im, g_gancho); g_gancho = g_sub_im; }
  _Static_assert(MH_SUB_DATA + sizeof(struct sub_area) <= MH_RIT_DATA && MH_RIT_DATA + sizeof(struct rit) <= 0xFA000, "dados do sub grandes demais");
  static struct sub_area a; memset(&a, 0, sizeof a);
  a.fn_orig = cur; a.vec_w0 = (uint32_t)(g_ext_addr[0] >> 8); a.vb_lo = (uint32_t)g_ext_addr[0]; a.vb_hi = (uint32_t)(g_ext_addr[0] >> 32);
  a.max_words = 2u << 20; a.on = 1;
  a.q.vb_lo = a.vb_lo; a.q.vb_hi = a.vb_hi; a.q.vec_w0 = a.vec_w0;   /* lim 0: nothing until the first reset */
  if (g_sub_hi) { a.lo = g_sub_lo; a.hi = g_sub_hi; fprintf(f, "envio: faixa legivel das listas mantida %#lx..%#lx\n", g_sub_lo, g_sub_hi); }   /* (80) no 10 s wait after a switch */
  { uint64_t d0 = g_ext_addr[0], m0 = (uint64_t)(g_ext_desc[0][7] & 0x00ffffffu) << 16;   /* copy area: same offset within 2 MiB */
    if (m0 > d0 && m0 - d0 <= (32ULL << 20)) { a.cp_size = ((d0 & 0x1fffff) + (m0 - d0) + 0x40000 + 0x1fffff) & ~0x1fffffULL; a.cp_size2 = 0; a.cp_size = 0; a.cp_want = 0; }   /* no allocation: the copy goes into the XRS area */
    fprintf(f, "envio: copia dos vetores: dados %#lx metadados %#lx -> area de %lu MiB\n", d0, m0, a.cp_size >> 20); }
  if (kernel_proc_copyin(pid, &a, A, sizeof a)) { fprintf(f, "envio: dados nao gravados\n"); return; }
  uint64_t magic = SUB_MAGIC; kernel_proc_copyin(pid, &magic, A, 8);
  /* only the register-write hook (sceAgcCbSetShRegisterRangeDirect); the submit hook stays out */
  { uint64_t so = kernel_proc_getlong(pid, MH_SHR_GOT), ss = sym(pid, "libSceAgc.sprx", "sceAgcCbSetShRegisterRangeDirect");
    if (so && (so == ss || !ss)) { kernel_proc_copyin(pid, &so, A + __builtin_offsetof(struct sub_area, shr_fn), 8); kernel_proc_copyin(pid, &so, A + __builtin_offsetof(struct sub_area, q.fn), 8); kernel_proc_copyin(pid, &so, A + __builtin_offsetof(struct sub_area, m.real), 8);
      cur = g_sub_orig = so; uint64_t sm = sub_entry(g_gancho); g_sm = 0; g_sub_rc = write_code(pid, MH_SHR_GOT, &sm, 8) ? -1 : 0; }
    else g_sub_rc = -1;
    fprintf(f, "envio: SetShRegisterRangeDirect GOT %#lx (sistema %#lx) gancho rc=%d\n", so, ss, g_sub_rc); }
  g_sub_orig = cur; g_sub_stg = stg; g_sub_vec = g_ext_addr[0]; g_sm_next = mono_ms() + 3000;
  fprintf(f, "envio: gancho %d rc=%d (codigo %u bytes em %#lx, vetores %#lx)\n", g_gancho, g_sub_rc, (unsigned)(g_sub_im ? sizeof SUB : sizeof SUB0), code, g_sub_vec);
}
static void sub_install(pid_t pid, FILE *f, uint64_t stg, uint64_t fn_submit) {   /* (RC25b) one clear line when it fails, and nobody waits for the copy */
  int was = g_sub_rc; if (was == 1) g_gancho = gancho_want();
  sub_install1(pid, f, stg, fn_submit);
  if (was == 1 && g_sub_rc != 1) { g_sub_fail = g_sub_rc != 0;
    if (g_sub_fail) fprintf(f, "ERRO: A COPIA DOS VETORES NAO FOI INSTALADA (motivo nas linhas \"envio:\" acima): o XRS segue com os vetores do jogo, sem esperar por ela\n"); } }
static void sub_uninstall(pid_t pid, FILE *f) {
  if (g_sub_rc != 0) return;
  g_sm = 0;
  int r = write_code(pid, MH_SHR_GOT, &g_sub_orig, 8); g_sub_rc = 2;
  fprintf(f, "envio: gancho devolvido rc=%d\n", r);
}
static void sub_report(pid_t pid, FILE *f) {
  if (g_sub_rc != 0) return;
  static struct sub_area a; if (kernel_proc_copyout(pid, g_sub_stg + MH_SUB_DATA, &a, sizeof a)) return;
  if (!a.hi && (a.n || a.shr_hits)) {   /* contiguous readable range (process map) around the submitted list: sub.c only walks inside it */
    uint64_t at = a.n ? a.ring[(a.n - 1) & (SUB_RING - 1)].words : a.shr_cb[0], lo = 0, hi = 0;   /* without the submit hook: the block of the reset list */
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid}; size_t sz = 0;
    if (!sysctl(mib, 4, NULL, &sz, NULL, 0)) { sz = sz * 4 / 3; char *map = malloc(sz);
      if (map && !sysctl(mib, 4, map, &sz, NULL, 0)) {
        for (int pass = 0; pass < 64; pass++) { int grew = 0;
          for (char *p2 = map; p2 < map + sz;) { struct kinfo_vmentry *ve = (struct kinfo_vmentry *)p2; if (ve->kve_structsize <= 0) break; p2 += ve->kve_structsize;
            if (!(ve->kve_protection & 1)) continue;
            if (!hi && at >= ve->kve_start && at < ve->kve_end) { lo = ve->kve_start; hi = ve->kve_end; grew = 1; }
            else if (hi && ve->kve_start == hi && ve->kve_end - lo <= (8ULL << 30)) { hi = ve->kve_end; grew = 1; }
            else if (hi && ve->kve_end == lo && hi - ve->kve_start <= (8ULL << 30)) { lo = ve->kve_start; grew = 1; } }
          if (!grew) break; } }
      free(map); }
    if (hi) { uint64_t lh[2] = {lo, hi}; kernel_proc_copyin(pid, lh, g_sub_stg + MH_SUB_DATA + __builtin_offsetof(struct sub_area, lo), 16); g_sub_lo = lo; g_sub_hi = hi; }
    fprintf(f, "envio: faixa legivel das listas %#lx..%#lx\n", lo, hi); }
  if (g_gancho == 2) return;
  if (g_gancho) fprintf(f, "envio: gancho %d, reinicio da memoria dos vetores %lu (ultimo no quadro %lu), %u referencias no ultimo quadro, filtro do registrador %s\n", g_gancho, a.shr_hits, a.shr_frame_last, a.ref_last_n, g_flt_bad ? "fora nesta sessao" : a.flt_on ? "ligado" : "desligado");
  else {
  fprintf(f, "envio: registradores gravados %lu, reinicio da memoria dos vetores %lu (ultimo no quadro %lu, agora %lu); ultima chamada reg %#x n=%u\n",
          a.shr_calls, a.shr_hits, a.shr_frame_last, a.shr_frame, a.shr_reg_last, a.shr_n_last);
  fprintf(f, "  por quadro (chamadas / ordem das marcadas):");
  for (int q = 1; q <= 6; q++) { uint32_t k = (uint32_t)((a.shr_frame - q) & 15); fprintf(f, " %u/%08x", a.shr_per_frame[k], a.shr_hit_idx[k]); }
  fprintf(f, "\n"); }
  fprintf(f, "  copia: area %#lx (rc %d, %lu MiB) estado %d, %lu copias (ultima no quadro %lu), %lu sem espaco, cursor estranho %lu\n",
          a.cp_va, a.cp_rc, a.cp_size >> 20, a.cp_want, a.cp_n, a.cp_frame, a.cp_skip, a.cp_badcur);
  fprintf(f, "  objeto da lista na marcada: %#lx %#lx %#lx %#lx %#lx %#lx\n", a.shr_cb[0], a.shr_cb[1], a.shr_cb[2], a.shr_cb[3], a.shr_cb[4], a.shr_cb[5]);
}

/* Panel menu: draws the panel (menu_draw.h) and uploads only the rows that changed. ovmenu.comp just
 * blends the image over the frame. On open, the image is marked ready (UI word 2) once uploaded; on
 * close, word 0 (menu visible) disables the pass in the same frame. */
static uint32_t g_ovbuf[MD_OW * MD_OH_MAX], g_ovprev[MD_OW * MD_OH_MAX], g_ovtmp[MD_OW * MD_OH_MAX];
static int g_ovimg = -1, g_ov_was_open; static uint64_t g_ov_open_ms;
static int ov_find_img(void) {   /* the ovmenu pass: (target, UI = -11, menu image) */
  for (uint32_t i = 0; i < g_lp->npasses; i++) { const struct lp_pass *p = &g_lp->passes[i];
    if (p->nbind == 3 && p->ref[1] == -11 && p->type[2] == 'B' && p->ref[2] >= 0) return p->ref[2]; }
  return -1;
}
static void menu_present(pid_t pid, FILE *f, struct mh_state *s, uint64_t now_ms) {
  /* any pipe that has the ovmenu pass; the image has its own buffer */
  int img = (s->stage == 5 && s->pipe_kind >= 1 && s->pipe_kind <= LP_NPIPES && (g_lp == LP_PIPES[s->pipe_kind - 1] || (g_lp == &EXL && LP_PIPES[s->pipe_kind - 1] == &EXB))) ? ov_find_img() : -1;   /* combo: EXL stands in for EX(I) */
  int on = img >= 0;
  if (on != g_ovmenu || img != g_ovimg) { g_ovmenu = on; g_ovimg = img; g_ov_ready = 0; g_ov_was_open = 0; }
  if (!g_ovmenu) return;
  if (!g_menu_open) { if (g_ov_ready) g_ov_ready = 0; g_ov_was_open = 0; return; }
  if (g_big || g_big_ui == 1 || g_big_req) return;   /* the small menu's image is lent to the big menu (atlas, list, background); (RC17) not drawn while the full menu is on its way */
  if (!g_ov_was_open) { g_ov_was_open = 1; g_ov_open_ms = now_ms; memset(g_ovprev, 0xff, sizeof g_ovprev); g_ov_dirty = 1; }
  (void)g_ov_open_ms; if (!g_ov_dirty) return;
  g_ov_dirty = 0;
  static struct mt_view v; menu_view_tabs(&v);   /* compact menu */
  int h = mt_render(g_ovtmp, MD_OW, MD_OH_MAX, &v);
  int off = 0;   /* anchored at the top: the title does not move */
  memset(g_ovbuf, 0, sizeof g_ovbuf);
  memcpy(g_ovbuf + (size_t)off * MD_OW, g_ovtmp, (size_t)(h + off <= MD_OH_MAX ? h : MD_OH_MAX - off) * MD_OW * 4);
  /* only the row ranges that changed (merging ranges less than 16 rows apart) */
  #define OV_ROWDIFF(y) memcmp(g_ovbuf + (size_t)(y) * MD_OW, g_ovprev + (size_t)(y) * MD_OW, MD_OW * 4)
  /* Changes go up in pieces with the panel on screen; worst case it completes 1-2 frames later. */
  for (int y0 = 0; y0 < MD_OH_MAX; y0++) {
    if (!OV_ROWDIFF(y0)) continue;
    int y1 = y0, gap = 0;
    for (int k = y0 + 1; k < MD_OH_MAX && gap < 16; k++) { if (OV_ROWDIFF(k)) { y1 = k; gap = 0; } else gap++; }
    size_t a = (size_t)y0 * MD_OW, n = (size_t)(y1 - y0 + 1) * MD_OW;
    g_atlas_ok = 0;   /* the small menu's image overwrites the atlas of the big menu/counter */
    if (upload(pid, lp_img_addr(g_ovimg) + a * 4, g_ovbuf + a, n * 4, f, "menu") == 0) memcpy(g_ovprev + a, g_ovbuf + a, n * 4);
    else g_ov_dirty = 1;
    y0 = y1;
  }
  #undef OV_ROWDIFF
  if (!g_ov_ready) { g_ov_ready = 1; ui_push(pid); }
}
/* Big menu (menu_big.h): atlas (once per open), list on every change, UI word 5 and the game's pause. */
static uint64_t g_bmid_drawn_pad; static float g_bmid_drawn = -1; static uint64_t g_blive_ms;
static uint32_t g_blist[16384]; static int g_bimg_l = -1, g_bimg_a = -1, g_batlas, g_big_was, g_bslot; static uint64_t g_big_t;
static const void *g_big_lp;
static void big_find(void) {   /* the draw pass: (target, UI = -11, list, atlas, background, sampler, N+1) */
  g_bimg_l = g_bimg_a = -1;
  for (uint32_t i = 0; i < g_lp->npasses; i++) { const struct lp_pass *p = &g_lp->passes[i];
    if (p->nbind == 7 && p->ref[1] == -11 && p->type[2] == 'B' && p->type[3] == 'B' && p->ref[2] >= 0 && p->ref[3] >= 0) { g_bimg_l = p->ref[2]; g_bimg_a = p->ref[3]; return; } }
}
/* numbers for the Summary/Debug counter (filled where the injector already measures) */
static uint32_t g_st_real10, g_st_tela10, g_st_ok, g_st_skip, g_st_late10[10], g_st_skip10[10], g_st_i10, g_st_sync;
static float g_st_slack, g_st_ftmin, g_st_ftavg, g_st_ftmax, g_st_list_ms; static uint64_t g_st_lsum, g_st_ln;
static double g_tsc_mhz, g_m30; static unsigned g_m30n;   /* (RC24) mid frame, mean of the 30 s line */
static uint64_t g_ra_lsum, g_ra_ln;   /* (RC13) our list's GPU time for the dynamic resolution of the Lossless + Guard engine */
int sceKernelGetCpuTemperature(int *); int sceKernelGetSocSensorTemperature(int, int *); long sceKernelGetCpuFrequency(void);
static void big_pause(pid_t pid) { uint32_t n = 6; kernel_proc_copyin(pid, &n, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, pause_inj), 4); }
static void big_present(pid_t pid, FILE *f, uint64_t now_ms) {
  int ok = g_ovmenu && g_ovimg >= 0;
  if (ok && g_big_lp != (const void *)g_lp) { big_find(); g_big_lp = (const void *)g_lp; g_batlas = 0; g_atlas_ok = 0; }
  ok = ok && g_bimg_l >= 0;
  if (ok != g_big_ok) { g_big_ok = ok; fprintf(f, "menu grande: %s\n", ok ? "disponivel" : "fora deste modo"); if (g_menu_open) ui_push(pid); }
  if (g_big_req) { g_big_req = 0; if (ok && g_menu_open && !g_big) { big_open(); g_batlas = 0; g_big_t = now_ms; ui_push(pid); fprintf(f, "menu grande aberto\n");
      if (g_bpause && !g_paused_us) { big_pause(pid); g_paused_us = 1; } } }
  if (g_big && (!g_menu_open || !ok)) big_close();   /* the shortcut closed everything or the mode changed */
  if (g_big) {
    g_big_was = 1;
    if (!g_batlas) {
      if (now_ms - g_big_t < 60) return;   /* the small menu must have left the screen (UI word 2) before its image is overwritten */
      if (!g_atlas_ok) { if (upload(pid, lp_img_addr(g_bimg_a), MG_ATLAS, sizeof MG_ATLAS, f, "atlas") != 0) return; g_atlas_ok = 1; }
      g_batlas = 1; g_bdirty = 1;
    }
    if (now_ms - g_blive_ms >= 1000) { g_blive_ms = now_ms; if (g_bmid_ok && fabsf(g_bmid_ms - g_bmid_drawn) >= 0.05f) g_bdirty = 1; }   /* live bar */
    if (g_bdirty) { g_bdirty = 0; g_bmid_drawn = g_bmid_ms; mg_begin(); big_build(); int nw = mg_finish(g_blist, (int)(sizeof g_blist / 4));
      /* Two halves: write to the one the GPU is not reading, then switch word 6 (never draws a half-written list). */
      int ns = g_bslot ^ 1;
      if (nw <= 0 || upload(pid, lp_img_addr(g_bimg_l) + (uint64_t)ns * 16384 * 4, g_blist, (uint64_t)nw * 4, f, 0) != 0) { g_bdirty = 1; return; }
      g_bslot = ns; g_big_lb = (uint32_t)ns * 16384u; if (g_big_ui == 1) ui_push(pid);
      { struct timespec te; clock_gettime(CLOCK_MONOTONIC, &te); uint64_t e = (uint64_t)te.tv_sec * 1000 + te.tv_nsec / 1000000;   /* stall diagnostic */
        if (g_big_press_ms) { fprintf(f, "menu grande: lista %d bytes, %lu ms do botao ate a GPU (envio %lu ms)\n", nw * 4, e - g_big_press_ms, e - now_ms); g_big_press_ms = 0; } } }
    if (g_big_ui != 1) { g_big_ui = 1; ui_push(pid); }
    return;
  }
  if (g_big_was) {   /* just closed: ~200 ms of the generated frame only; the small menu is uploaded again; release the pause */
    g_big_was = 0; g_batlas = 0;
    if (g_paused_us) { big_pause(pid); g_paused_us = 0; }
    g_big_ui = 2; g_bclose_ms = now_ms; g_ov_ready = 0; memset(g_ovprev, 0xff, sizeof g_ovprev); g_ov_dirty = 1; ui_push(pid);
    return;
  }
  if (g_big_ui == 2 && now_ms - g_bclose_ms > 200) { g_big_ui = 0; ui_push(pid); }
}
/* FPS counter: measures over the last second */
static uint64_t g_lc, g_lg, g_lt;
static uint64_t g_min_on;   /* floor per frame: value and what is currently set in the game */
static int g_veil, g_load_ph;   /* defined with the loading indicator, below */
static void ov_update(pid_t pid, struct mh_state *s) {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  uint64_t now = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
  uint32_t on = 0u; (void)g_veil; (void)g_load_ph; /* the old counter is gone (on = 0); the card goes through the counter list */
  if (g_lt && now > g_lt) {
    double dt = (now - g_lt) / 1e6;
    /* same order as the struct: ov_on, ov_real10, ov_tela10 */
    uint32_t v[3] = {on, (uint32_t)((s->calls - g_lc) * 10.0 / dt + 0.5), (uint32_t)((s->calls - g_lc + s->gen_frames - g_lg) * 10.0 / dt + 0.5)};
    g_st_real10 = v[1]; g_st_tela10 = v[2];
    if (g_tsc_mhz > 0) {   /* time between displayed flips (last 32 frames) */
      uint32_t n = s->ring_i < 32 ? s->ring_i : 32, i0 = s->ring_i - n; float mn = 1e9f, mx = 0, sm = 0; int c = 0;
      for (uint32_t j = 1; j < n; j++) { uint32_t a = (i0 + j - 1) & 31, b = (i0 + j) & 31;
        if (s->ring[b].last_flip_tsc == s->ring[a].last_flip_tsc) continue;
        float d = (float)((s->ring[b].last_flip_tsc - s->ring[a].last_flip_tsc) / g_tsc_mhz / 1000.0); if (d <= 0 || d > 500) continue;
        if (d < mn) mn = d; if (d > mx) mx = d; sm += d; c++; }
      if (c) { g_st_ftmin = mn; g_st_ftmax = mx; g_st_ftavg = sm / c; } }
    kernel_proc_copyin(pid, v, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ov_on), sizeof v);
  }
  /* floor only while frames are being generated (not while loading, paused or off) */
  { uint64_t want = s->gen_frames - g_lg >= 5 ? g_min_ticks : 0;
    if ((want != g_min_on || (!want && s->min_ticks)) && !kernel_proc_copyin(pid, &want, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, min_ticks), 8)) g_min_on = want; }
  g_lc = s->calls; g_lg = s->gen_frames; g_lt = now;
}
/* pacing diagnostics: intervals between game frames and state of the display queue */
static double g_tsc_mhz;
static uint64_t rd_tsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
/* Warp calibration: with /data/lpz/warp_cal_on and low-latency mode running, logs per game frame the pad
 * and the camera turn measured on the GPU (vg_ex_cam: mean of the background vectors) to /data/lpz/warp_cal.csv */
static FILE *g_wc; static uint32_t g_wc_last; static int g_wc_ref = -1, g_wc_on;
static void warp_cal_tick(pid_t pid, const struct mh_state *s, uint64_t now_ms) {
  static int chk;
  if (s->pipe_kind != 10 && s->pipe_kind != 11) g_wc_ref = -1;   /* pipe changed: find the buffer again */
  if (++chk % 100 == 1) g_wc_on = dev_on("/data/lpz/warp_cal_on");
  if (!g_wc_on || s->stage != 5 || (s->pipe_kind != 10 && s->pipe_kind != 11) || (g_lp != &EXB && g_lp != &EXL)) { if (g_wc) { fclose(g_wc); g_wc = 0; } return; }
  if (g_wc_ref < 0)
    for (uint32_t i = 0; i < g_lp->npasses; i++) { const struct lp_pass *p = &g_lp->passes[i];
      if (p->nbind == 3 && p->ref[0] == -20 && p->ref[1] == -21 && p->type[2] == 'B') { g_wc_ref = p->ref[2]; break; } }
  if (g_wc_ref < 0) return;
  uint32_t e[5] = {0, 0, 0, 0, 0}; kernel_proc_copyout(pid, lp_img_addr(g_wc_ref) + 64, e, 20);
  if (e[3] == g_wc_last) return;
  g_wc_last = e[3];
  uint8_t st[4] = {128, 128, 128, 128}; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, pad_sticks), st, 4);
  if (!g_wc) { g_wc = fopen("/data/lpz/warp_cal.csv", "a"); if (!g_wc) return; fprintf(g_wc, "ms,quadro,lx,ly,rx,ry,dx,dy,pontos,zp\n"); }
  { float zp; memcpy(&zp, &e[4], 4); fprintf(g_wc, "%llu,%u,%u,%u,%u,%u,%.2f,%.2f,%u,%.5f\n", (unsigned long long)now_ms, e[3], st[0], st[1], st[2], st[3], (int32_t)e[0] / 256.0, (int32_t)e[1] / 256.0, e[2], zp); }
  if (e[3] % 30 == 0) fflush(g_wc);
}
static void pace_report(FILE *f, struct mh_state *s) {
  if (!g_tsc_mhz) { uint64_t a = rd_tsc(); usleep(200000); g_tsc_mhz = (rd_tsc() - a) / 200000.0; }
  uint32_t n = s->ring_i < 32 ? s->ring_i : 32, i0 = s->ring_i - n;
  if (n < 3) return;
  char ln[1600]; int k = snprintf(ln, sizeof ln, "ritmo (ms entre entregas):");
  for (uint32_t j = 1; j < n; j++) {
    uint32_t a = (i0 + j - 1) & 31, b = (i0 + j) & 31;
    k += snprintf(ln + k, sizeof ln - k, " %.1f", (s->ring[b].tsc - s->ring[a].tsc) / g_tsc_mhz / 1000.0);
  }
  fprintf(f, "%s\n", ln);
  k = snprintf(ln, sizeof ln, "fila: trocas/entrega,pendentes,tela:");
  for (uint32_t j = 1; j < n; j++) {
    uint32_t a = (i0 + j - 1) & 31, b = (i0 + j) & 31;
    k += snprintf(ln + k, sizeof ln - k, " %lu,%u,%u", s->ring[b].flips - s->ring[a].flips, s->ring[b].pending, s->ring[b].curbuf);
  }
  fprintf(f, "%s\n", ln);
  k = snprintf(ln, sizeof ln, "limitador fila_max=%d: espera_us,pend_depois,gcq:", s->fila_max);
  for (uint32_t j = 1; j < n; j++) { uint32_t b = (i0 + j) & 31; k += snprintf(ln + k, sizeof ln - k, " %u,%u,%u", s->ring[b].wait_us, s->ring[b].pend_after, s->ring[b].gcq); }
  fprintf(f, "%s\n", ln);
  fprintf(f, "limitador: esperas=%lu media_us=%lu estouros=%lu\n", s->lat_waits, s->lat_waits ? s->lat_wait_us / s->lat_waits : 0, s->lat_timeouts);
  k = snprintf(ln, sizeof ln, "controle (26t): leituras,-,ms da entrada da troca ate a 1a leitura (somar espera_us):");
  for (uint32_t j = 1; j < n; j++) { uint32_t b = (i0 + j) & 31;
    double ms = s->ring[b].pad_age ? s->ring[b].pad_age / g_tsc_mhz / 1000.0 : -1;
    k += snprintf(ln + k, sizeof ln - k, " %u,%u,%.1f", s->ring[b].pad_cnt, s->ring[b].pad_thr, ms); }
  fprintf(f, "%s\n", ln);
  fprintf(f, "anti-lag: al_us=%u vezes=%u dormiu_media_us=%u\n", s->al_us, s->al_n, s->al_n ? s->al_slept / s->al_n : 0);
  k = snprintf(ln, sizeof ln, "ms entre trocas exibidas:");
  for (uint32_t j = 1; j < n; j++) {
    uint32_t a = (i0 + j - 1) & 31, b = (i0 + j) & 31;
    if (s->ring[b].last_flip_tsc != s->ring[a].last_flip_tsc)
      k += snprintf(ln + k, sizeof ln - k, " %.1f", (s->ring[b].last_flip_tsc - s->ring[a].last_flip_tsc) / g_tsc_mhz / 1000.0);
  }
  fprintf(f, "%s\n", ln);
}
/* Running count of stumbles: a game frame that did not turn into exactly 2 flips on screen (with frame
 * generation on, each game frame = generated + real). Reported every 30 s. */
static uint32_t g_tr_last; static uint64_t g_tr_n, g_tr_bad;
/* (RC22) the same stumbles told apart. A game frame that lands right at the flip edge is counted as 3 flips and the next one as 1:
 * nothing was held on screen while the queue was full. One event = 1 or 2 bad frames in a row; it is a real stall when one of them
 * arrived with the queue at 2 or less, or took more than 36.5 ms; otherwise it is only the edge. */
#define TR_REAL(ms, q) ((ms) > 36.5 || (q) <= 2u)
static uint64_t g_tr_real, g_tr_edge; static int g_ev_n, g_ev_real;
static void tr_event(int bad, int real) {
  if (bad) { g_ev_real |= real; g_ev_n++; }
  if (!g_ev_n || (bad && g_ev_n < 2)) return;
  if (g_ev_real) { g_tr_real++; g_rep_real++; } else { g_tr_edge++; g_rep_edge++; }
  g_ev_n = g_ev_real = 0; }
/* Detail of each stumble: up to 40 lines per 30 s report, in /data/lpz/tropecos.txt
 *   jogo_ms = interval between this game frame and the previous one (33.3 = normal)
 *   antes_ms = interval of the previous frame; trocas = flips on screen between the two (2 = right)
 *   pend/pos = frames pending in the queue on arrival / after the limiter; espera = us held by the limiter
 *   gcq = state of the game's command queue; tela = buffer on screen */
static FILE *g_trf; static uint32_t g_trf_lines, g_dbl_last;
/* game time between frames, split by frame generation [0] off / [1] on: total, late (> 34.5 ms) and sum */
static uint64_t g_it_n[2], g_it_late[2]; static double g_it_sum[2], g_it_max[2];
/* (RC9) busy time of each game frame with frame gen on (interval minus our pacing wait and the anti-lag sleep): the raw interval is
 * held at >= 32.5 ms by the floor, so it cannot show the load. Read and reset once per second by res_auto_tick. */
static float g_bz[128]; static int g_bz_n;
/* (RC9) latency per mode (trip_report): 0 XRS Sync, 1 combo on foot, 2 combo driving. Same samples as the al_us/espera_us lines. */
static int g_cb_veh; static double g_lm_ms[9], g_lm_wait[9], g_lm_pad[9]; static unsigned long g_lm_n[9], g_lm_np[9];
static int lat_mode(void);
/* (RC21 adianta_auto) samples for the adaptive early release: per second the mean limiter wait (espera) and the frames that did not
 * turn into 2 flips, with frame generation on. Read and zeroed by ad_tick. */
static double g_ad_ws; static uint32_t g_ad_n, g_ad_bad;
static unsigned g_ltw[4];   /* (RC24) late frames by the limiter's wait in the frame before: > 3 ms, 1 us..3 ms, 0; [3] seconds of the window with the game paused */
/* (RC24) game paused: the depth does not change AND the game builds under 3000 register writes per frame (paused 1088, walking 17-40
 * thousand; hook sample every 10 s), or our own menu paused it. The still seconds before the first sample count back. */
static int g_parado;
static void pausa_tick(FILE *f, int t, uint32_t mud, uint32_t smp) {
  static int run, conf, seq; int still = smp && mud * 200u < smp;
  if (g_paused_us) { g_parado = 1; g_ltw[3]++; g_rep_par++; run = conf = 0; seq = g_cpf_seq; return; }
  if (!still) { run = conf = 0; seq = g_cpf_seq; g_parado = 0; return; }
  run++;
  if (g_cpf_seq != seq) { seq = g_cpf_seq; if (run < 2) return; int p = g_cpf >= 0 && g_cpf < 3000;
    if (p && !conf) { g_ltw[3] += (unsigned)run; g_rep_par += run; conf = 1; g_parado = 1; fprintf(f, "t=%d jogo PAUSADO ha %d s (%.0f chamadas/quadro, profundidade parada)\n", t, run, g_cpf); return; }
    conf = p; }
  g_parado = conf; if (conf) { g_ltw[3]++; g_rep_par++; } }
static void trip_sample(struct mh_state *s) {
  if (s->ring_i < 3) { g_tr_last = s->ring_i; return; }
  if (!g_tsc_mhz) { uint64_t a0 = rd_tsc(); usleep(200000); g_tsc_mhz = (rd_tsc() - a0) / 200000.0; }
  uint32_t from = s->ring_i - g_tr_last > 30 ? s->ring_i - 30 : g_tr_last;
  int on = s->fg_on ? 1 : 0;
  for (uint32_t i = from + 1; i < s->ring_i; i++) {
    uint32_t a = (i - 1) & 31, b = i & 31, z = (i - 2) & 31;
    double ms = (s->ring[b].tsc - s->ring[a].tsc) / g_tsc_mhz / 1000.0;
    if (ms > 0 && ms < 200) { g_it_n[on]++; g_it_sum[on] += ms; if (ms > 34.5) { g_it_late[on]++; if (on) { uint32_t w = s->ring[a].wait_us; g_ltw[w > 3000 ? 0 : w ? 1 : 2]++; } } if (on && !g_parado) { g_rep_jn++; g_rep_jl += ms > 34.5; } if (ms > g_it_max[on]) g_it_max[on] = ms;
      if (on) { int m = lat_mode(); if (m >= 0) { g_lm_n[m]++; g_lm_ms[m] += ms; g_lm_wait[m] += s->ring[b].wait_us / 1000.0;
        if (s->ring[b].pad_age) { g_lm_np[m]++; g_lm_pad[m] += s->ring[b].pad_age / g_tsc_mhz / 1000.0; } } }
      if (on) { g_ad_ws += s->ring[b].wait_us / 1000.0; g_ad_n++; }
      if (on && g_bz_n < 128) { double bz = ms - s->ring[b].wait_us / 1000.0 - (s->al_n ? s->al_us / 1000.0 : 0.0); g_bz[g_bz_n++] = (float)(bz > 0 ? bz : 0); } }
    if (!on) continue;
    uint64_t d = s->ring[b].flips - s->ring[a].flips;
    g_tr_n++; g_rep_frames++;
    int real = d != 2 && TR_REAL(ms, s->ring[b].pending); tr_event(d != 2, real);
    if (d != 2) {
      g_tr_bad++; g_ad_bad++;
      if (g_trf && g_trf_lines < 40) {
        g_trf_lines++;
        fprintf(g_trf, "jogo_ms=%.1f antes_ms=%.1f trocas=%lu pend=%u pos=%u espera=%u gcq=%u tela=%u %s\n",
                (s->ring[b].tsc - s->ring[a].tsc) / g_tsc_mhz / 1000.0, (s->ring[a].tsc - s->ring[z].tsc) / g_tsc_mhz / 1000.0,
                d, s->ring[b].pending, s->ring[b].pend_after, s->ring[b].wait_us, s->ring[b].gcq, s->ring[b].curbuf, real ? "TRAVADA" : "borda");
      }
    }
  }
  g_tr_last = s->ring_i - 1;
}
#include "passo.h"   /* (RC25d) tune passo_jogo */
static void resumo30(pid_t pid, FILE *f, int t, struct mh_state *s) {   /* (RC24) one line with everything that a comparison of builds or keys needs */
  if (!g_it_n[1]) return;
  fprintf(f, "t=%d RESUMO 30 s: atrasados %.1f%% | travadas %lu | periodo %.2f ms (max %.1f) | meio %.2f ms | lista real %.2f ms | fila GPU: espera nossa %.2f, lista %.2f, jogo+meio %.2f ms (%d quadros) | gancho %.0f chamadas/quadro %.0f us | anti-lag %.2f ms | piso %.0f us (rapido em %.0f%%) | adianta %.1f ms | chaves gancho=%d antilag=%g piso=%g adianta=%g adianta_auto=%g enxuto=%g(%d) fila_max=%d passo_jogo=%g(%s) | %s\n",
          t, 100.0 * g_it_late[1] / g_it_n[1], (unsigned long)g_tr_real, g_it_sum[1] / g_it_n[1], g_it_max[1], g_m30n ? g_m30 / g_m30n : -1.0, g_st_list_ms, g_gf_n ? g_gf_a / g_gf_n : -1.0, g_gf_n ? g_gf_b / g_gf_n : -1.0, g_gf_nc ? g_gf_c / g_gf_nc : -1.0, g_gf_n,
          g_gancho == 2 ? 0.0 : g_cpf, g_gancho == 2 ? 0.0 : g_hus, g_r_al, g_piso < 0 ? 32500.0 : (double)g_piso, g_piso < 0 ? g_r_fast : 0.0, g_tsc_mhz > 0 ? s->early_ticks / 1000.0 / g_tsc_mhz : 0.0, g_gancho, tune_num("antilag", -1.0f), tune_num("piso", 32500.0f), tune_num("adianta", 4.0f), tune_num("adianta_auto", 1.0f), tune_num("enxuto", -1.0f), g_enx, s->fila_max, tune_num("passo_jogo", 0.0f), passo_name(passo_read(pid)), g_ltw[3] ? "PAUSADO (nao usar)" : "jogando");
  g_m30 = 0; g_m30n = 0; g_gf_a = g_gf_b = g_gf_c = 0; g_gf_n = g_gf_nc = 0; }
static void trip_report(FILE *f, int t, struct mh_state *s) {
  for (int k = 0; k < 2; k++) if (g_it_n[k]) {
    fprintf(f, "t=%d tempo do jogo (frame gen %s): media %.1f ms, max %.1f ms, atrasados %.1f%% (%lu de %lu)%s\n", t, k ? "LIGADA" : "desligada",
            g_it_sum[k] / g_it_n[k], g_it_max[k], 100.0 * g_it_late[k] / g_it_n[k], g_it_late[k], g_it_n[k], g_ltw[3] ? " [JOGO PAUSADO em parte: nao usar]" : "");
    if (k && g_ltw[3]) fprintf(f, "t=%d jogo PAUSADO em %u s desta janela: NAO usar como trecho liso\n", t, g_ltw[3] > 30 ? 30 : g_ltw[3]);
    if (k && g_ltw[0] + g_ltw[1] + g_ltw[2]) fprintf(f, "t=%d atrasados pela espera do limitador no quadro anterior: %u com mais de 3 ms, %u com ate 3 ms, %u com 0\n", t, g_ltw[0], g_ltw[1], g_ltw[2]);
    g_it_n[k] = g_it_late[k] = 0; g_it_sum[k] = g_it_max[k] = 0;
  }
  { static const char *NM[9] = {"XRS Sync", "combo a pe", "combo dirigindo", "combo-mg a pe", "combo-mg dirigindo", "Lossless + Guard", "MihawkGen sync", "MihawkGen + Guard", "Lossless sync"};
    for (int m = 0; m < 9; m++) if (g_lm_n[m]) {
      fprintf(f, "t=%d latencia [%s]: quadro %.2f ms, espera_us media %.2f ms, entrada->leitura %.2f ms, anti-lag %u us, fila_max=%d (%lu amostras)\n", t, NM[m],
              g_lm_ms[m] / g_lm_n[m], g_lm_wait[m] / g_lm_n[m], g_lm_np[m] ? g_lm_pad[m] / g_lm_np[m] : -1.0, s->al_us, s->fila_max, g_lm_n[m]);
      g_lm_n[m] = g_lm_np[m] = 0; g_lm_ms[m] = g_lm_wait[m] = g_lm_pad[m] = 0; } }
  memset(g_ltw, 0, sizeof g_ltw);
  if (!g_tr_n) return;
  fprintf(f, "t=%d tropecos: %lu em %lu quadros do jogo (%.1f%%), fila_max=%d, quadros extras: %u | travadas reais %lu, borda %lu\n", t, g_tr_bad / 2, g_tr_n, 100.0 * g_tr_bad / 2 / g_tr_n, s->fila_max, s->dbl_frames - g_dbl_last, g_tr_real, g_tr_edge);
  g_tr_real = g_tr_edge = 0;
  g_dbl_last = s->dbl_frames;
  if (!g_trf) g_trf = fopen("/data/lpz/tropecos.txt", "w");
  if (g_trf) { fprintf(g_trf, "--- t=%d: %lu de %lu entregas fora de 2 trocas, fila_max=%d\n", t, g_tr_bad, g_tr_n, s->fila_max); fflush(g_trf); }
  g_trf_lines = 0;
  g_tr_n = g_tr_bad = 0;
}
/* The game's display: buffers 0 and 1 of the table, format (24 HDR / 28 SDR), reset flag and state of the 3rd-buffer routine. */
struct disp_id { uint64_t b0, b1; uint32_t reset, cave; uint8_t fmt; };   /* reset: only byte 0xE3BDD40 */
static int disp_read(pid_t pid, struct disp_id *d) {
  memset(d, 0, sizeof *d);
  return !kernel_proc_copyout(pid, BASE + 0xE3BEE20, &d->b0, 8) && !kernel_proc_copyout(pid, BASE + 0xE3BEE40, &d->b1, 8) &&
         !kernel_proc_copyout(pid, BASE + 0xE3BDD40, &d->reset, 1) && !kernel_proc_copyout(pid, BASE + 0xE7C6F80, &d->cave, 4) &&
         !kernel_proc_copyout(pid, MH_FMT_ADDR, &d->fmt, 1);
}
/* At start the game may switch SDR/HDR and rebuild the display buffers a few times (idea from gk-lpz-lsfg).
 * Proceed only after 8 s unchanged (buffers, format, no reset, 3rd buffer ready); after 2 min go on anyway. */
static void disp_settle(pid_t pid, FILE *f) {
  struct disp_id a, b; int tries = 0; time_t t0 = time(NULL);
  while (time(NULL) - t0 < 120 && find_game() == pid) {
    int ok = disp_read(pid, &a) && a.b0 && a.b1 && !a.reset && a.cave == 2 && (a.fmt == 24 || a.fmt == 28);
    for (int i = 0; ok && i < 32; i++) { usleep(250000);
      ok = find_game() == pid && disp_read(pid, &b) && !memcmp(&a, &b, sizeof a); }
    tries++;
    if (ok) { fprintf(f, "tela do jogo firme: formato %u (%s), 3o buffer pronto, %d tentativa(s), %ld s\n", a.fmt,
                      a.fmt == 24 ? "HDR" : "SDR", tries, (long)(time(NULL) - t0)); return; }
    sleep(1);
  }
  disp_read(pid, &a);
  fprintf(f, "tela do jogo nao firmou em 2 min (formato %u, reset %u, 3o buffer %u): seguindo assim mesmo\n", a.fmt, a.reset, a.cave);
}
/* Publishes the lists (slots) in the game's state and enables them (stage 5). */
static struct disp_id g_disp0; static int g_disp0_ok;   /* the game's display, read together with g_game */
/* ex_order: 0 = not low latency; 1 = real first with 1 buffer of ours; 2 = with the 4th buffer the predicted
 * frame alternates (game buffer 0 -> 3rd, buffer 1 -> 4th) and the list does not wait for the display. */
static int32_t ex_mode(uint32_t kind) {
  if (kind != 10 || dev_on("/data/lpz/ex_sem_ordem")) return 0;
  return g_gen2 && !dev_on("/data/lpz/ex_um_buffer") ? 2 : 1;
}
static void pipe_publish(pid_t pid, struct mh_state *s) {
  if (fg_stopped(pid)) return;   /* do not re-enable (stage 5) a routine that has stopped: it would release the memory again */
#define PUB(field) kernel_proc_copyin(pid, &s->field, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, field), sizeof s->field)
  PUB(slot_words); PUB(slot_ov); PUB(slot_rc); PUB(slot_cap); PUB(off_stream); PUB(off_ui); PUB(nvar); PUB(solo0); PUB(pipe_kind);
  s->dbl_pend_max = g_set.fila > 0 ? (uint32_t)g_set.fila : 4;   /* extra frame: only with the queue at its normal level */
  PUB(off_dbl); PUB(dbl_words); PUB(dbl_ov); PUB(gen_idx2); PUB(dbl_ticks); PUB(dbl_pend_max); PUB(dbl_on);
  uint32_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, hist), 4);
  apply_live(pid); ui_push(pid);
  { const struct disp_id *d = &g_disp0; if (g_disp0_ok && d->b0 && d->b1) {   /* the routine checks this every frame */
      /* the display as it was when the game's buffers were read (g_game), not as it is now */
      s->disp_buf1 = d->b1; s->disp_reset = d->reset; s->disp_fmt = d->fmt; s->disp_buf0 = d->b0;
      PUB(disp_buf1); PUB(disp_reset); PUB(disp_fmt); PUB(disp_buf0); } }
  int32_t st = 5; kernel_proc_copyin(pid, &st, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, stage), 4);
#undef PUB
}
/* Pipeline setup: code, constants, tables (k, h, pass), lists (k, h) + game only, font, black image. */
static int ext_scan(pid_t pid, FILE *f);
static uint32_t g_ext_cnt[2];
static int g_vg_started, g_vg_early;   /* frame generation already started this session; held when the intro was skipped */
/* Has the game really started? Reads 16 chunks of 256 bytes of the chosen depth texture straight from
 * memory and counts words with content and words that changed since the last read. On the loading
 * screen depth is empty/static; with the 3D scene it fills and changes every frame. Returns chunks read. */
static int dp_probe(pid_t pid, int k, uint64_t a, uint32_t w, uint32_t h, uint32_t *nz, uint32_t *chg) {
  static uint32_t prv[2][16][64]; static uint64_t prv_a[2];
  uint32_t (*prev)[64] = prv[k];
  uint32_t cur[64]; int ok = 0; uint64_t sz = (uint64_t)w * h * 4;
  *nz = *chg = 0;
  if (!a || sz < 0x100000) return 0;
  if (prv_a[k] != a) { memset(prv[k], 0, sizeof prv[k]); prv_a[k] = a; }
  for (int i = 0; i < 16; i++) {
    uint64_t off = (sz / 18 * (uint64_t)(i + 1)) & ~255ULL;
    if (kernel_proc_copyout(pid, a + off, cur, sizeof cur)) continue;
    ok++;
    for (int j = 0; j < 64; j++) { if (cur[j]) (*nz)++; if (cur[j] != prev[i][j]) (*chg)++; prev[i][j] = cur[j]; }
  }
  return ok;
}
static int ext_ready(void) { return g_ext_addr[0] && g_ext_addr[1] && g_ext_cnt[0] >= 30 && g_ext_cnt[1] >= 60; }
static const char *g_why = "";   /* short reason for the stop notice */
/* Largest vector/depth texture each pipe accepts (the vg_* shaders index y * EW + x): the 60% pipes
 * (LH50, LG50, MG) up to 2304x1296, MG1440 up to 2/3 of a 1440p output, the others 67%. */
static void ext_max(const struct lp_pipe *p, uint32_t *w, uint32_t *h) {
  int p60 = p == &LH50 || p == &LG50 || IS_MG(p);
  *w = p == &MG1440 ? 2560u : p == &MG1080 ? 1920u : p60 ? 2304u : 2580u; *h = p == &MG1440 ? 1440u : p == &MG1080 ? 1080u : p60 ? 1296u : 1452u;
  if (p == &EX || p == &EXB || p == &EXL) { *w = 3840u; *h = 2160u; return; }   /* XRS: game buffers at any resolution up to 100% */
  if (p == &LG50 && lp_out_1440()) { *w = 2560u; *h = 1440u; } else if (p == &LG50 && lp_out_1080()) { *w = 1920u; *h = 1080u; } /* smaller outputs: native scene up to 1920x1080 */
}
static void rep_sizes(uint32_t *v) { v[0] = g_out_w; v[1] = g_out_h; v[2] = g_ext_w[0]; v[3] = g_ext_h[0]; }
static int ext_fits(void) { uint32_t w, h; ext_max(g_lp, &w, &h); return g_ext_w[0] <= w && g_ext_h[0] <= h + (h == 2160u ? 0u : 16u); }
/* XRS Sync: tune "sync" (0 off, 1 copy of N+1, 2 50% blend) and "syncbud" (ms, cost + margin) */
static float g_sync_md = 0, g_sync_bud = 2, g_sync_tol = 0, g_sync_mix = 1, g_sync_dil = 0, g_shut_ang = 0.5f, g_shut_cap = 24, g_sync_guard = 1, g_adianta = 4; /* shutter: angle (0 = off) and maximum trail (1080p px); syncguard: 1 HUD zone, 2 Guard check; adianta: ms of early release */
static uint32_t g_mid_words[2];
static int g_rapido = 1;   /* (79) tune "rapido": fast loading (1, embedded default) or the old behaviour (0) */
static void busy_begin(FILE *f, const char *what); static void busy_end(void);
static int g_mid_rb;   /* step of the live rebuild of the mid list (tune_tick): 0 idle, 1 list unpublished, 2 rewrite */
/* (RC9) effective state of the menu options (big menu rows): NULL = works as saved; else the reason, shown in the row */
static int fx_pending(float g); static int g_fsr_full;
static const char *opt_eff_why(int id) {
  if (!g_lp || g_set.modo != 8 || !g_set.fg) return 0;
  int t = btk_find(id); float v = t >= 0 ? btk_val(t) : 0;
  switch (id) {
  case B_T_LSGH: if (v > 0.5f && (g_hdr_now || g_out_w != 3840u)) return g_hdr_now ? "not in HDR" : "4K only"; return 0;   /* (RC10) */
  case B_FLX: return 0;   /* (RC13) the row is the engine */
    if (v > 9.5f && v < 10.5f) return "not ready";
    if (v > 10.5f) return g_lp == &EXL && g_cb_var ? 0 : g_combo_crash ? "blocked: last session crashed" : g_combo_block ? "blocked until restart" : g_combo_built && !g_combo_ok && g_cb_var ? "MihawkGen not ready" : "not active yet";   /* (RC12) MihawkGen combo */
    if (fx_pending(v)) return "applies after loading";   /* Off <-> Lossless is live (combo, since build 80): never pending */
    if (v > 9.5f) return "not ready";   /* (RC10) FSR flow off in this build */
    if (v > 8) return g_lp == &EXL ? 0 : g_cbm_bad ? "Lossless not ready" : "not active yet";
    if (v <= 0) return 0; /* fall through */
  case B_FLX2: case B_SOL: case B_CUT:
    if (v <= 0) return 0; if (lp_out_small()) return "4K only"; if (g_lite_on) return "Lite on"; if (g_mid_rb) return "applying"; if (g_mid_skip) return "not loaded"; return 0;
  case B_MBLUR: case B_T_B2: return !g_set.blur || b2_eff() > 0 ? 0 : "not loaded";
  case B_T_PROTA: return v > 0 && g_prota_np == 0 ? "no player box now" : 0;
  case B_T_SOMBRA2: if (v > 0 && g_lp == &EXB && (tune_num("camada", 0.0f) >= 0.5f || tune_num("memvet", 0.0f) >= 0.5f)) return "off with Shadow layer";   /* (RC18) B needs cam2; the rigid detector keeps rg_cam */
    /* fall through */
  case B_T_MIX: return v > 0 && g_lp != &EXB ? "XRS pipe not active" : 0;
  case B_T_BORDA: return v > 0 && b2_eff() <= 0 ? "needs XRS Smoothing loaded" : 0;
  case B_T_ICON: return v > 0 && !g_ic_ok ? "icon pass not loaded" : 0;
  }
  return 0;
}
static void lp_mid_setup(pid_t pid, FILE *f, struct mh_state *s);
/* (RC9) "fluxo" classes: 0 off, 1 FSR flow in zones (1..8, old "fluxo 5"), 2 Lossless combo (9: no FSR flow), 3 FSR on the whole
 * screen with XRS on the character (10, combo scheme). The class is taken at the opening and never switched live: turning the FSR
 * flow on live (LEVE list -> full list) crashed the game (12/12, cause not seen in a log yet). A new class waits for the next loading. */
static float g_fx_open = -1;
/* (RC9) the optical flow choice of THIS opening: t_fluxo from config.txt (the menu's saved value), read before the first pipe is
 * built; tune.txt can still hold the previous session's value at that moment (every change needed two restarts). No key = tune. */
static float fluxo_open(void) {
  static float v = -2; if (v > -1.5f) return v;
  FILE *c = fopen("/data/lpz/config.txt", "r"); char l[160]; v = -1;
  if (c) { while (fgets(l, sizeof l, c)) if (!strncmp(l, "t_fluxo=", 8)) v = (float)atof(l + 8); fclose(c); }
  if (v < 0) { FILE *tf = fopen("/data/lpz/tune.txt", "r"); char k[32]; float x; v = 0; if (tf) { while (fscanf(tf, "%31s %f", k, &x) == 2) if (!strcmp(k, "fluxo")) v = x; fclose(tf); } }
  return v;
}
static int fx_class(float g) { return g < 0.5f ? 0 : g < 8.5f ? 1 : g < 9.5f ? 2 : g < 10.5f ? 0 : 2; }   /* (RC14) 12 = MihawkGen in XRS Sync timing: class 2 too */   /* (RC12) 10 = FSR: dropped (= off); 11 = MihawkGen combo (same class as the Lossless combo) */
static int fx_combo(float g) { return (g >= 8.5f && g < 9.5f) || (g >= 10.5f && g < 13.5f); }   /* (RC15) + 13 = Lossless sync */   /* (RC14) + 12 = MihawkGen sync (syncmg.h) */   /* the combo: 9 Lossless, 11 MihawkGen */
static int hud_ext_img(void);
static int fx_cbvar(float g) { return g >= 10.5f && g < 11.5f ? 1 : g >= 11.5f && g < 12.5f ? 2 : g >= 12.5f && g < 13.5f ? 3 : 0; }
static const char *cb_var_name(int v) { return v == 3 ? "Lossless sync" : v == 2 ? "MihawkGen sync" : v ? "MihawkGen" : "Lossless"; }
static float fluxo_eff(float g) {
  if (g_fx_open < 0) g_fx_open = fluxo_open();
  int co = fx_class(g_fx_open) == 2 ? 0 : fx_class(g_fx_open), cg = fx_class(g) == 2 ? 0 : fx_class(g);
  float e = cg == co ? g : g_fx_open; return e >= 8.5f ? 0.0f : e;   /* 9 = combo: the FSR flow stays off. (RC10) 10 = FSR: not ready (its optical flow
   * measures 7-30% of the real motion on the 4K bench: doubled picture), off until fixed; the saved choice stays */
}
static int fx_pending(float g) { int co = fx_class(g_fx_open) == 2 ? 0 : fx_class(g_fx_open), cg = fx_class(g) == 2 ? 0 : fx_class(g); return g_fx_open >= 0 && cg != co; }
static int g_fsr_full;   /* (RC9) FSR on the whole screen running (fluxo 10 at the opening, 4K, full list) */
/* the flow switches from tune.txt, read the same way as tune_tick: 1 = mid list without the flow chain (LEVE) */
static int mid_skip_tune(void) {
  return 1;   /* (RC20) the flow chain is out of the build (stubs at every size): always the LEVE list */
  if (g_native || lp_out_small()) return 1;   /* (RC6) 1080p/1440p: the flow chain is 4K only (RC8: its kernels are stubs there), always the LEVE list */
  FILE *tf = fopen("/data/lpz/tune.txt", "r"); if (!tf) return 0;
  float gen = 0, sol = 1, flx2 = 1, corte = 1; char k[32]; float x;
  while (fscanf(tf, "%31s %f", k, &x) == 2) { if (!strcmp(k, "fluxo")) gen = x; if (!strcmp(k, "contraluz")) sol = x; if (!strcmp(k, "fluxo2")) flx2 = x; if (!strcmp(k, "corte")) corte = x; }
  fclose(tf); gen = fluxo_eff(gen);   /* (RC9) class fixed at the opening; "fluxo 9" = combo (the FSR flow stays off) */
  return gen < 0.5f && flx2 < 0.5f && sol < 0.5f && corte < 0.5f;
}
static int g_lp_uploads;   /* lsfg_upload calls: 0 at boot, then pipe switches */
static float tune_num(const char *key, float def);
/* (TEST90 WP3) EXT word 107 of the world icons: tune "icones" 0 = off, 1 = TEST90 (bit 0; car-anchored icon/prompt fix in cb_ic),
 * 2 = TEST86 behaviour (bit 0 + bit 4). Bit 1 = capture (cap_once), bit 2 = cb_bc bench, bit 3 = lt_cap. cb_ic keeps 1 hysteresis bit per 64x64 block in EXT 128..191. */
#define IC_WORD() (tune_num("icones", 1.0f) < 0.5f ? 0u : tune_num("icones", 1.0f) >= 1.5f ? 17u : 1u)
static int g_combo_boot;   /* (80) the first upload went straight to the combo */
/* (TEST81-LITE) tune "lite": XRS Lite in the mid list (lite.h). Only with the XRS pipe EXB (not with the combo); 0 = TEST81's list */
static int lite_eff(void) {   /* (TEST86-LITE) list kind bits: 1 Lite, 2 + XRS in the combo masks (tune lite_xrs, default 1), 4 game camera (tune lite_cam, default 0) */
  if (g_native || !(g_lp == &EXB && g_lt_ok && tune_num("lite", 0.0f) >= 0.5f)) return 0;   /* (RC6) native: 4K only */
  return 1 | (tune_num("lite_xrs", 1.0f) >= 0.5f ? 2 : 0) | (tune_num("lite_cam", 0.0f) >= 0.5f ? 4 : 0); }
/* (TEST90 WP1) tune "leve2" (final.h): kernels "2" in the standard XRS mid list. Only with EXB, never with a Lite list.
 * 0 = TEST86 list; 1 = everything (default); >= 2 = mask (2 gdec2, 4 lap2, 8 vg_ext dispatch; other bits ignored) */
static int leve2_want(int lite) {
  if (!(g_lp == &EXB && g_fn_ok) || lite) return 0;
  float v = tune_num("leve2", 1.0f); int m = v < 0.5f ? 0 : v < 1.5f ? LV2_ALL : ((int)v & LV2_ALL);
  if (tune_num("memvet", 0.0f) >= 0.5f || tune_num("camada", 0.0f) >= 0.5f) m &= ~LV2_CAM;   /* (TEST90 WP2) the rigid detector needs rg_cam itself */
  return m; }
/* (RC22) "enxuto" in effect: the blur pass only leaves when the 4 strengths it reads are 0 in the tune (EXT 43, 46, 96 and 217) */
static int enx_want(int lite) {
  float v = tune_num("enxuto", (float)ENX_ALL); int m = v >= 0.5f && v < 256.0f ? (int)(v + 0.5f) & ENX_ALL : 0;
  if ((m & ENX_MBL) && (g_lp != &EXB || lite || !g_b2_on || tune_num("blur2", 4.0f) > 0.0f || tune_num("borda", 0.0f) > 0.0f || tune_num("desfoque", 0.0f) > 0.0f || tune_num("suave", 0.0f) > 0.0f)) m &= ~ENX_MBL;
  return m; }
/* (RC24b) "lsl_portao": only the sync pipes of other engines (Lossless sync, MihawkGen sync) change with it */
static int lsl_sync(void) { return g_lp == &EXL && g_sy_hist != 0; }
static int lsl_want(void) { float v = tune_num("lsl_portao", 1.0f); return v >= 1.5f ? 2 : v >= 0.5f; }   /* (RC25) 1 = entry stub (default), 2 = RC24b condition packet */
static void enx_note(FILE *f, int t) { fprintf(f, "t=%d enxuto=%.0f mascara efetiva=%d (relogios por passe %s, passe do desfoque %s)\n", t, tune_num("enxuto", (float)ENX_ALL), g_enx, g_enx & ENX_TS ? "fora" : "na lista", g_enx & ENX_MBL ? "fora: tudo em 0" : "na lista"); }
static void leve2_note(pid_t pid, FILE *f, int t) {   /* log + EXT word 114 = mask in use (no kernel reads it; bench captures carry it) */
  fprintf(f, "t=%d leve2=%.0f mascara=%#x (gdec2 %s, lap2+lwa2+lwb2 %s, vg_ext %s, cam2 %s)%s%s\n", t, tune_num("leve2", 1.0f), (unsigned)g_leve2, g_leve2 & LV2_GDEC ? "sim" : "nao",
          g_leve2 & LV2_LAP ? "sim" : "nao", g_leve2 & LV2_EXT ? "32x32" : "normal", g_leve2 & LV2_CAM ? "sim" : "nao", g_fn_ok ? "" : " - sem o bloco 3: ", g_fn_ok ? "" : g_fn_why);
  if (!g_lp) return;
  for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) { uint32_t m = (uint32_t)g_leve2; kernel_proc_copyin(pid, &m, lp_img_addr((int)i) + 114 * 4, 4); break; } }
static const char *lite_desc(int m) { return !m ? "desligado" : (m & 2) ? ((m & 4) ? "ligado + XRS nas mascaras, camera do jogo" : "ligado + XRS nas mascaras (personagem, carro, HUD, fantasma)") : ((m & 4) ? "ligado (puro), camera do jogo" : "ligado (puro)"); }
static void lite_refuse_note(FILE *f, int t) {   /* lite 1 asked while the combo runs: say it once per request */
  static int told; int want = tune_num("lite", 0.0f) >= 0.5f, refused = want && g_lp == &EXL;
  if (refused && !told) { fprintf(f, "t=%d XRS Lite: recusado (Lossless/combo ligado; o Lite so roda no XRS puro)\n", t); notify("LPZ: XRS Lite needs Optical flow = XRS (Lossless is on)"); }
  told = refused; }
/* (TEST81-LITE) the extra code block must not touch the new counter/Guard (same free space after the font) nor the mid lists */
static int xc_ok(FILE *f) {
  uint64_t a = XC_OFF, b = (uint64_t)XC_OFF + XC_LEN; int bad = b > MH_OFF_DBL;
  if (g_ovk >= 0 && g_ovk_off < b && g_ovk_off + OUT_SZ(OVK) > a) bad = 1;
  if (g_gdk >= 0 && g_gdk_off < b && g_gdk_off + OUT_SZ(GDK) > a) bad = 1;
  if (bad) fprintf(f, "codigo extra: sem espaco em %#x+%#x (contador %#lx guard %#lx)\n", XC_OFF, XC_LEN, (unsigned long)g_ovk_off, (unsigned long)g_gdk_off);
  return !bad; }
#ifdef LPZ_G6
#include "../g6/runtime.h"
#endif
static int lsfg_upload(pid_t pid, FILE *f, struct mh_state *s) {
  g_va = s->va; g_lp = LP_PIPES[s->pipe_kind - 1];
  if (g_combo_act) remove(CB_GUARD);   /* leaving a combo session that ran (or is being rebuilt): the next upload sets it again */
  g_combo_act = 0;
  if (!g_lp_uploads && s->pipe_kind == 10 && !g_combo_want && g_combo_ok && !g_combo_block &&
      (fx_combo(fluxo_open()) || tune_num("combo", 0) >= 0.5f)) {   /* (RC11) Lossless = the combo again, built at open */   /* (RC9) 9 = Lossless (10 = FSR, not the combo), from config.txt; (80) combo saved: the first upload builds EXL directly (no EX -> EXL switch 3 s later) */
    g_combo_want = 1; g_combo_boot = 1; fprintf(f, "combo: pedido na abertura (fluxo do tune = Lossless): monta direto o XRS + Lossless\n"); }
  { static int told; if (!told && g_combo_crash && (fx_combo(fluxo_open()) || tune_num("combo", 0) >= 0.5f)) { told = 1;   /* (80) say it once */
      fprintf(f, "combo: Lossless pedido mas bloqueado (queda na sessao anterior): fica o XRS\n"); notify("LPZ: Lossless optical flow blocked - the last session crashed. Restart the game to try again"); } }
  if (s->pipe_kind == 10 && g_combo_want && !g_combo_block) {   /* XRS combo: Optical flow = Lossless (combo.h) */
    if (cb_other() && g_lp != &EXL) g_combo_built = 0;   /* (RC12) other generator / Guard asked: build again */
    if (!g_combo_built) { cb_build(); fprintf(f, "combo: montagem (%s): %s\n", cb_var_name(g_cb_var), g_combo_why); if (g_combo_ok) fprintf(f, "combo: memoria: %s\n", g_combo_map); }
    if (g_combo_ok) g_lp = &EXL; else fprintf(f, "combo: recusado (%s), fica o XRS\n", g_combo_why);
  }
  cb_menu_sync();
#ifdef LPZ_G6
  g6_prepare(pid, f, s);
#endif
  const uint64_t offt = g_lp == &EXL ? EX.off_tables : g_lp->off_tables;   /* free code space ends where EX's tables start (EXL's tables live in dead image space) */
  g_sync_pipe = 0; for (uint32_t p = 0; p < g_lp->npasses; p++) if (g_lp->passes[p].mode == 10) g_sync_pipe = 1;
  g_vg_hold = 0;
  if (g_lp->need_ext && !g_ext_addr[0] && !ext_scan(pid, f)) { fprintf(f, "vetores do jogo: texturas nao achadas\n"); g_why = " - the game's images weren't found"; return 0; }
  if (g_lp->need_ext && !ext_ready()) {                 /* loading screen: the textures are still provisional */
    g_vg_hold = 1; fprintf(f, "vetores do jogo: esperando o jogo carregar (vetores %u, profundidade %u referencias)\n", g_ext_cnt[0], g_ext_cnt[1]);
  } else if (g_lp->need_ext && !g_vg_started) {
    /* Textures already final on the first setup: the intro was skipped and the game is still loading.
     * Hold generation for a few seconds and release only with stable textures on a new scan. */
    g_vg_hold = 1; g_vg_early = 1; fprintf(f, "vetores do jogo: prontos ja na montagem (intro pulada?): frame gen espera o jogo assentar\n");
  }
  uint32_t emw, emh; ext_max(g_lp, &emw, &emh); if (emh != 1452u && emh != 2160u) emh += 16;   /* +16: provisional loading-screen texture at 60% (2304x1312) */
  if (g_lp->need_ext && (!g_ext_addr[0] || !g_ext_addr[1] || g_ext_w[0] > emw || g_ext_h[0] > emh)) {
    fprintf(f, "vetores do jogo: texturas fora do previsto (%ux%u)\n", g_ext_w[0], g_ext_h[0]);
    g_why = " - this console or game version isn't supported (PS5 Pro and game 1.002.002 aren't)";
    /* with VI-Patch's 1080p option on, the notice says what to change */
    if (vi_on("1080p")) { g_why = " - set 1080p=0 in /data/vi-patch/vipatch.txt and restart the game";   /* the file may be left over from an old VI-Patch */ fprintf(f, "  (VI-Patch com 1080p ligado: aviso pede para desligar)\n"); }
    remove("/data/lpz/modo_em_teste");   /* deliberate refusal, not a crash (the crash guard must not switch modes) */
    return 0; }
  if (0 && !g_vg_hold && (g_ext_w[0] != 2304u || g_ext_h[0] < 1296u)) {   /* disabled */
    fprintf(f, "FSR 3: so em 60%% nesta versao (texturas %ux%u)\n", g_ext_w[0], g_ext_h[0]); remove("/data/lpz/modo_em_teste"); return 0; }
  /* Counter: its code goes into free space in the allocation (after the font; otherwise the rest of the code area). */
  static uint32_t ovk[(sizeof OVK_CODE > sizeof OVK1440_CODE ? sizeof OVK_CODE : sizeof OVK1440_CODE) / 4];
  _Static_assert(sizeof OVK1080_CODE <= sizeof ovk, "OVK1080");
  const size_t ovk_len = OUT_SZ(OVK);
  g_ovk = -1;
  for (uint32_t i = 0; i < g_lp->npasses; i++) if (lp_is_ov(&g_lp->passes[i])) { g_ovk = g_lp->passes[i].k; break; }
  if (g_ovk >= 0) {
    uint64_t a = (g_lp->off_ui + 4096 + FONT_LEN + 255) & ~255ULL, lim = g_lp->off_images;
    if (s->pipe_kind == 9 && lim > MH_OFF_DBL) lim = MH_OFF_DBL;                   /* MihawkGen: the double lists live there */
    if (a + ovk_len > lim) { a = ((uint64_t)g_lp->code_len + 255) & ~255ULL; lim = offt; }
    if (a + ovk_len <= lim) {
      const uint32_t *oc = OVK_SEL(CODE); const uint16_t *oh = OVK_SEL(HI);
      unsigned nh = OUT_NHI(OVK);
      memcpy(ovk, oc, ovk_len);
      for (unsigned j = 0; j < nh; j++) ovk[oh[j]] = (ovk[oh[j]] & 0xffff0000u) | ((uint32_t)(g_va >> 32) & 0xffffu);
      g_ovk_off = a;
    } else g_ovk = -1;
  }
  fprintf(f, "contador de FPS: %s\n", g_ovk >= 0 ? "novo" : "o do pacote (sem espaco para o novo)");
  /* Guard: right after the counter, in the same free space; only if pass and kernel match the expected Guard. */
  /* each output size uses the Guard compiled for it */
  static uint32_t gdk[(sizeof GDK_CODE > sizeof GDK1440_CODE ? sizeof GDK_CODE : sizeof GDK1440_CODE) / 4];
  _Static_assert(sizeof GDK1080_CODE <= sizeof gdk, "GDK1080");
  const uint32_t *gdk_code = GDK_SEL(CODE); const uint16_t *gdk_hi = GDK_SEL(HI);
  const size_t gdk_len = OUT_SZ(GDK), gdk_nhi = OUT_NHI(GDK);
  g_gdk = -1;
  for (uint32_t i = 0; i < g_lp->npasses; i++) if (lp_is_guard(&g_lp->passes[i])) { g_gdk = g_lp->passes[i].k; break; }
  if (g_gdk >= 0 && (g_lp->kernels[g_gdk].npush != 2 || g_lp->kernels[g_gdk].scratch || ((g_lp->kernels[g_gdk].rsrc2 >> 1) & 31) != ((GDK_SEL(R2) >> 1) & 31))) g_gdk = -1;
  if (g_gdk >= 0 && g_ovk >= 0) {
    uint64_t a = (g_ovk_off + ovk_len + 255) & ~255ULL, lim = g_lp->off_images;
    if (s->pipe_kind == 9 && lim > MH_OFF_DBL) lim = MH_OFF_DBL;
    if (g_ovk_off < offt && offt <= g_lp->off_images) lim = offt;   /* (RC14) MGM keeps its tables after the images */                                                 /* the counter went into the rest of the code area */
    if (a + gdk_len <= lim) {
      memcpy(gdk, gdk_code, gdk_len);
      for (unsigned j = 0; j < gdk_nhi; j++) gdk[gdk_hi[j]] = (gdk[gdk_hi[j]] & 0xffff0000u) | ((uint32_t)(g_va >> 32) & 0xffffu);
      g_gdk_off = a;
    } else g_gdk = -1;
  } else g_gdk = -1;
  fprintf(f, "Guard: %s%s\n", g_gdk >= 0 ? "novo (HUD que muda a 60 FPS)" : "o do pacote", g_gdk >= 0 && GDK_IS1440() ? ", 1440p" : g_gdk >= 0 && GDK_IS1080() ? ", 1080p" : "");
  /* (RC10) lsg_hud proof: the Guard pass binds the game's HUD layer (-22 = g_ext_addr[2], the texture XRS's gmont reads), the real frame and the generated frame */
  if (g_gdk >= 0) for (uint32_t i = 0; i < g_lp->npasses; i++) if (lp_is_guard(&g_lp->passes[i])) { const struct lp_pass *gp = &g_lp->passes[i];
    fprintf(f, "Guard: passe %u k%u anterior=%d atual=%d camada do HUD=%d (%#lx) gerado=%d, lsg_hud %s (palavra 12 bit 4096)\n", i, gp->k, gp->ref[1], gp->ref[2], gp->ref[6],
            (unsigned long)g_ext_addr[2], gp->ref[9], GDK_IS1440() || GDK_IS1080() ? "sem efeito abaixo do 4K" : "disponivel"); break; }
  uint64_t tbl_bytes = 2ULL * LP_NVAR * g_lp->npasses * (uint64_t)g_lp->table_sz;
  uint8_t *code = malloc(g_lp->code_len), *tables = calloc(1, tbl_bytes), *streams = calloc(1, 8 * MH_STREAM_SLOT);
  if (!code || !tables || !streams) { free(code); free(tables); free(streams); return 0; }
  memcpy(code, g_lp->code, g_lp->code_len);
  uint32_t hi = (uint32_t)(g_va >> 32);
  for (unsigned j = 0; j < g_lp->nhipatch; j++) { uint32_t *w = (uint32_t *)code + g_lp->hipatch[j]; *w = (*w & 0xffff0000u) | (hi & 0xffffu); }
  b2_prep(1); g_ml = g_lp == &EXB && g_fn_send ? ml_want(leve2_want(lite_eff())) : 0;   /* (RC25) before the lists: the real one depends on it */   /* (TEST92-BLUR2) the real list carries mbl2r only if block XC3 goes up below (fn_upload uses the same decision) */
  for (int k = 0; k < 2; k++) for (int h = 0; h < LP_NVAR; h++) for (uint32_t p = 0; p < g_lp->npasses; p++)
    lp_build_table((uint32_t *)(tables + ((uint64_t)(k * LP_NVAR + h) * g_lp->npasses + p) * (uint64_t)g_lp->table_sz), &g_lp->passes[p], k);
  memset(s->slot_words, 0, sizeof s->slot_words); memset(s->slot_ov, 0, sizeof s->slot_ov); memset(s->slot_rc, 0, sizeof s->slot_rc);
  memset(s->slot_cap, 0, sizeof s->slot_cap);
  for (int k = 0; k < 2; k++) {
    uint32_t ovn;
    for (int h = 0; h < LP_NVAR; h++) {
      int slot = k * LP_NVAR + h;
      s->slot_words[slot] = lp_build_stream((uint32_t *)(streams + slot * MH_STREAM_SLOT), k, h, 0, s->slot_ov[slot], &ovn, s->slot_cap[slot]);
    }
    s->slot_words[6 + k] = lp_build_stream((uint32_t *)(streams + (6 + k) * MH_STREAM_SLOT), k, 0, 1, s->slot_ov[6 + k], &ovn, s->slot_cap[6 + k]);
  }
  for (int i = 0; i < 8; i++) if (s->slot_cap[i][1] && ((uint32_t *)(streams + i * MH_STREAM_SLOT))[s->slot_cap[i][0]] != 0xc0037600u) {   /* the blob restores this word (IB list) */
    fprintf(f, "captura: secao %d nao comeca com SET_SH_REG(3)%s\n", i, s->use_ib ? ": sem secao (lista IB)" : ""); if (s->use_ib) s->slot_cap[i][0] = s->slot_cap[i][1] = 0; }
  s->off_stream = g_lp->off_stream; s->off_ui = g_lp->off_ui; s->nvar = LP_NVAR; s->solo0 = 6;
  fprintf(f, "LSFG listas: %u %u %u / %u %u %u  so jogo %u %u palavras (fluxo %dx%d)\n", s->slot_words[0], s->slot_words[1], s->slot_words[2],
          s->slot_words[3], s->slot_words[4], s->slot_words[5], s->slot_words[6], s->slot_words[7], g_lp->flow_w, g_lp->flow_h);
  int big = 0; for (int i = 0; i < 8; i++) if (s->slot_words[i] * 4 > MH_STREAM_SLOT) big = 1;
#ifdef LPZ_G6
  if (g6_base) for (int i = 0; i < 8; ++i) if (!s->slot_words[i]) {
    free(code); free(tables); free(streams);
    fprintf(f, "G6: stream too large, retrying original XRS lists\n");
    g6_budget = 0;
    return lsfg_upload(pid, f, s);
  }
#endif
  static uint8_t zero[0x10000];
  int ok = !big &&
           upload(pid, g_va, code, g_lp->code_len, f, "codigo") == 0 &&
           (g_ovk < 0 || upload(pid, g_va + g_ovk_off, ovk, ovk_len, f, "contador") == 0) &&
           (g_gdk < 0 || upload(pid, g_va + g_gdk_off, gdk, gdk_len, f, "guard") == 0) &&
           upload(pid, g_va + g_lp->off_tables, tables, tbl_bytes, f, "tabelas") == 0 &&
           upload(pid, g_va + g_lp->off_mark, zero, 0x1000, f, "marcas") == 0 &&
           upload(pid, g_va + g_lp->off_const, g_lp->consts, g_lp->consts_len, f, "constantes") == 0 &&
           upload(pid, g_va + g_lp->off_stream, streams, 8 * MH_STREAM_SLOT, f, "listas") == 0 &&
           upload(pid, g_va + g_lp->off_ui + 4096, FONT, FONT_LEN, f, "fonte") == 0 &&
           upload(pid, lp_img_addr(g_lp->null_img), zero, 0x10000, f, "preta") == 0 &&
           (!g_lp->init || upload(pid, lp_img_addr(g_lp->init_img), g_lp->init, g_lp->init_len, f, "pesos") == 0) &&
           (g_lp != &EXL || cb_upload_code(pid, f)) &&   /* combo: its kernels + the pack's code, in dead space */
           ((g_lp != &EXB && g_lp != &EXL) || (xc_ok(f) && xc_upload(pid, f))) &&
           (g_lp != &EXB || fn_upload(pid, f));   /* (TEST90 WP1) kernels "2" (leve2): block XC3; a failure only turns leve2 off */   /* (TEST81-LITE) icons/gmont/bench/Lite code: its own block at XC_OFF */
  if (ok) { uint32_t a[4]; kernel_proc_copyout(pid, g_va, a, 16); ok = !memcmp(a, code, 16); fprintf(f, "conferencia ok=%d\n", ok); }
  if (ok && s->pipe_kind == 10) {   /* EXT 103 (gmont mixes with the Lossless frame) right away: 1 only with the combo pipe */
    float cv = g_lp == &EXL ? 1.0f : 0.0f; int ei = -1;
    for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) ei = (int)i; if (g_lp == &EXL && g_cb_var >= 2) ei = hud_ext_img();   /* (RC14) sync: EX's EXT (6), never the Guard's own (31) */
    if (ei >= 0) kernel_proc_copyin(pid, &cv, lp_img_addr(ei) + CB_EXT * 4, 4);   /* no mid list runs yet: "Lite + XRS" sets/clears it itself (lt_dmw/lt_rst) */
    if (ei >= 0 && g_lp == &EXL) { uint32_t sg = (uint32_t)tune_num("cbsegura", 15.0f); if (sg > 255) sg = 255;   /* (TEST80) mask flags (EXT 106) from the first frame; tune_tick keeps them live */
      uint32_t cf = (tune_num("cbpe", 1.0f) >= 0.5f ? 1u : 0u) | (tune_num("cbest", 0.0f) >= 0.5f ? 2u : 0u) | (tune_num("cbhist", 1.0f) >= 0.5f ? 4u : 0u) | (sg << 8);   /* (RC11) bit 2: character hysteresis */ kernel_proc_copyin(pid, &cf, lp_img_addr(ei) + 106 * 4, 4); }
    if (ei >= 0) { uint32_t ic = IC_WORD(); kernel_proc_copyin(pid, &ic, lp_img_addr(ei) + 107 * 4, 4);   /* (TEST81) world icons at 60 (EXT 107 bit 0) */
      fprintf(f, "icones do mundo: %s (%s)\n", g_ic_ok ? (ic == 1u ? "ligado (TEST90: icone preso a carro)" : ic ? "ligado (como a TEST86, tune icones 2)" : "desligado (tune icones 0)") : "sem o passe", g_ic_why);
      uint32_t ll = tune_num("lite_longe", 0.0f) >= 0.5f ? 1u : 0u; kernel_proc_copyin(pid, &ll, lp_img_addr(ei) + 112 * 4, 4); }   /* (TEST81-LITE) EXT 112 bit 0: Lite "longe" */
    g_combo_act = g_lp == &EXL;
    if (g_combo_act) { FILE *cg = fopen(CB_GUARD, "w"); if (cg) { fprintf(cg, "%s\n", CB_BUILD_ID); fclose(cg); } g_combo_t0 = -1; }
    fprintf(f, "combo: %s (pipe %u passes, %u no meio; LSFG %u passes, %u imagens)\n", g_combo_act ? (g_cb_var == 3 ? "LIGADO - Lossless + Guard completo no tempo do XRS Sync (sem geracao do XRS)" : g_cb_var == 2 ? "LIGADO - MihawkGen + Guard completo no tempo do XRS Sync (sem geracao do XRS)" : g_cb_var ? "LIGADO - MihawkGen na tela, XRS onde melhor" : "LIGADO - Lossless na tela, XRS onde melhor") : "desligado - XRS puro",
            g_lp->npasses, g_combo_act ? g_cb_nmid : 0, g_combo_act ? g_cb_npl : 0, g_combo_act ? g_cb_nimg : 0); }
  free(code); free(tables); free(streams);
  /* Live switch: the double lists of the previous mode share this area. Zero the counter positions (dbl_ov)
   * so the routine does not write the counter into the new mode's list. */
  s->dbl_words[0] = s->dbl_words[1] = 0; memset(s->dbl_ov, 0, sizeof s->dbl_ov);
  if (ok && s->pipe_kind == 9) lp_dbl_setup(pid, f, s);   /* extra frame (only with the 4th buffer) */
  if (ok && g_sync_pipe) {
    /* (TEST79) the mid list is built with the CURRENT flow switches: on a pipe switch always (TEST78 crashed when a
     * rebuild pending from before the switch rewrote the running list ~1 s later), at boot with "rapido 1" (no full ->
     * LEVE step at start); "rapido 0" keeps the boot as before (full list, LEVE a few seconds later). */
    int sw = g_lp_uploads > 0, want = mid_skip_tune();
    g_mid_rb = 0;
    if (sw || g_rapido) { if (want != g_mid_skip) fprintf(f, "lista do meio %s direto na %s (fluxo do tune)\n", want ? "LEVE" : "completa", sw ? "troca" : "montagem"); g_mid_skip = want; }
    g_lite_on = lite_eff(); lite_refuse_note(f, 0);   /* (TEST81-LITE) */
    if (g_lp == &EXB) { fprintf(f, "XRS Lite: %s na montagem (%s)\n", lite_desc(g_lite_on), g_lt_why); lt_enter(pid, f, g_lite_on); }   /* (TEST86-LITE) */
    if (g_lite_on && g_lp == &EXB) lt_log_passes(f, 0);   /* (TEST84-LITE) */
    g_enx = enx_want(g_lite_on); enx_note(f, 0);   /* (RC22) */
    g_lsl_pt = lsl_want();   /* (RC24b) */
    if (!g_fn_ok || !g_ml_ok) g_ml = 0;   /* (RC25) kernels not in memory */
    if (g_lp == &EXB) ml_note(f, 0);
    g_leve2 = leve2_want(g_lite_on); leve2_note(pid, f, 0);   /* (TEST90 WP1) */
    s2_write(pid, f, 0, 1);   /* (TEST90 WP2) EXT 113 before the mid list goes up */
    lp_mid_setup(pid, f, s); }
  else { g_lite_on = 0; g_leve2 = 0; }
  g_lp_uploads++;
  if (ok) pipe_publish(pid, s);
  return ok;
}
static int pipe_upload(pid_t pid, FILE *f, struct mh_state *s) {
  g_vg_hold = 0;
  if (!lp_out_ok(s->pipe_kind)) {   /* smaller swapchain: only MihawkGen + Guard has a pipe for it */
    fprintf(f, "modo %u sem pipe para a saida %ux%u: recusado\n", s->pipe_kind, g_out_w, g_out_h);
    notify("LPZ: this mode needs 4K output - XRS: set Output resolution to 4K"); return 0;
  }
  if (s->pipe_kind >= 1 && s->pipe_kind <= LP_NPIPES) return lsfg_upload(pid, f, s);
#ifdef LPZ_XRS_ONLY   /* no MihawkGen network: kind 0 does not exist in this build */
  fprintf(f, "build so XRS: tipo %u sem pipe\n", s->pipe_kind); return 0;
#else
  int ok = 0;
  uint8_t *code = malloc(sizeof MP_CODE), *tables = calloc(1, 0x20000), *streams = calloc(1, 5 * MH_STREAM_SLOT);
  if (!code || !tables || !streams) { free(code); free(tables); free(streams); return 0; }
    g_va = s->va;
    memcpy(code, MP_CODE, sizeof MP_CODE);
    uint32_t hi = (uint32_t)(g_va >> 32);
    for (unsigned j = 0; j < sizeof MP_HIPATCH / 4; j++) { uint32_t *w = (uint32_t *)code + MP_HIPATCH[j]; *w = (*w & 0xffff0000u) | (hi & 0xffffu); }
    for (int k = 0; k < 2; k++)
      for (int p = 0; p < MP_NPASSES; p++) build_table((uint32_t *)(tables + k * 0x10000 + p * 0x300), &MP_PASSES[p], k);
    memset(s->slot_words, 0, sizeof s->slot_words); memset(s->slot_ov, 0, sizeof s->slot_ov); memset(s->slot_rc, 0, sizeof s->slot_rc);
    memset(s->slot_cap, 0, sizeof s->slot_cap);
    s->slot_words[0] = build_stream((uint32_t *)streams, 0, 0, 0);
    s->slot_words[1] = build_stream((uint32_t *)(streams + MH_STREAM_SLOT), 1, 0, 0);
    s->slot_words[2] = build_stream((uint32_t *)(streams + 2 * MH_STREAM_SLOT), 0, 1, 0);
    s->slot_words[3] = build_stream((uint32_t *)(streams + 3 * MH_STREAM_SLOT), 0, 0, 1);
    s->slot_words[4] = build_stream((uint32_t *)(streams + 4 * MH_STREAM_SLOT), 1, 0, 1);
    for (int k = 0; k < 2; k++) { s->slot_ov[k][0] = g_ov_off[k][0]; s->slot_ov[k][1] = g_ov_off[k][1]; s->slot_ov[k][2] = g_ov_off[k][2]; s->slot_ov[3 + k][0] = g_ov_solo[k]; s->slot_rc[k] = g_rc_off[k]; }
    s->off_stream = MP_OFF_STREAM; s->off_ui = MP_OFF_UI; s->nvar = 1; s->solo0 = 3; s->pipe_kind = 0;
    fprintf(f, "MihawkGen listas: k0=%u k1=%u foto=%u so jogo=%u/%u palavras\n", s->slot_words[0], s->slot_words[1], s->slot_words[2], s->slot_words[3], s->slot_words[4]);
    static uint8_t zero[0x1000];
    ok = upload(pid, g_va + MP_OFF_CODE, code, sizeof MP_CODE, f, "codigo") == 0 &&
         upload(pid, g_va + MP_OFF_TABLES, tables, 0x20000, f, "tabelas") == 0 &&
         upload(pid, g_va + MP_OFF_MARK, zero, sizeof zero, f, "marcas") == 0 &&
         upload(pid, g_va + MP_OFF_STREAM, streams, 5 * MH_STREAM_SLOT, f, "listas") == 0 &&
         upload(pid, g_va + MP_OFF_UI + 4096, FONT, FONT_LEN, f, "fonte") == 0 &&
         upload(pid, g_va + MP_OFF_WEIGHTS, WEIGHTS, WEIGHTS_LEN, f, "pesos") == 0;
    if (ok) {   /* verify a sample of each region */
      uint32_t a[4];
      kernel_proc_copyout(pid, g_va + MP_OFF_CODE, a, 16); ok &= !memcmp(a, code, 16);
      kernel_proc_copyout(pid, g_va + MP_OFF_WEIGHTS + WEIGHTS_LEN - 16, a, 16); ok &= !memcmp(a, WEIGHTS + WEIGHTS_LEN - 16, 16);
      fprintf(f, "conferencia ok=%d\n", ok);
    }
    if (ok) {
      pipe_publish(pid, s);
    }
  free(code); free(tables); free(streams);
  return ok;
#endif
}
/* Crash guard for mode setup: a marker file with the kind; removed after 15 s of generating frames. */
#define MODE_GUARD "/data/lpz/modo_em_teste"
static int g_guard_msg = -2, g_guard_on, g_guard_t = -1; static uint64_t g_guard_frames;
static void guard_set(uint32_t kind) {
  FILE *gm = fopen(MODE_GUARD, "w"); if (gm) { fprintf(gm, "%u\n", kind); fclose(gm); }
  g_guard_on = 0; g_guard_t = -1;                        /* the main loop arms the countdown */
}
/* (RC10) Optical flow = "Lossless when driving": in a vehicle (Player state, combo_veic) the WHOLE engine becomes the standalone
 * Lossless + Guard (kind 8, the same pipe as modo "guard" from the menu, switched by the same live path); on foot, XRS.
 * A failed switch blocks it for the session (the user's mode is never changed). */
static int g_drv_block;
static int g_drv_in;     /* (RC16) pipe 8 was entered by the driving switch (not by the menu / tune "motor") */
static int g_sw_dead;    /* (RC16) the last switch failed and no engine runs: the next request switches from stage 3 too */
static int g_sw_retry;   /* (RC16) tune "motor N": switch even if the kind is the same (after a failure) */
static int drv_lossless(void) {
  if (g_set.modo != 8 || !g_has_lsfg || g_drv_block || tune_num("motor_veic", 0.0f) < 0.5f || tune_num("combo_veic", 0.0f) < 0.5f) return 0;   /* (RC11) off by default: tune motor_veic 1 */
  float g = tune_num("fluxo", 0.0f); return g >= 8.5f && g < 9.5f && lp_out_ok(8);
}
/* (RC10) tune lsg_hud (TEST row "HUD zones from the real frame"): in the Lossless + Guard pipe the Guard stops acting on the HUD;
 * inside the fixed HUD zones (combo_hud's: bars, money/weapon, minimap) the game's HUD layer pixels come from the real N+1 frame,
 * as XRS does; outside them (world icons/texts) the Lossless frame stays. vg_guard reads it as UI word 12 bit 4096 (4K Guard only).
 * 0 = Guard as before; 1 (default) = only while driving (the drv_lossless switch: pipe kind 8 with the user's mode XRS);
 * 2 = also the plain Lossless + Guard picked in the menu. Off in HDR (the Guard there has no reliable HUD layer) and below 4K. */
static uint32_t lsg_bit(void) {
  if (g_out_w != 3840u || g_out_h != 2160u) return 0;
  if (g_hdr_now && !(g_lp == &LG50 && g_set.modo == 6 && tune_num("lsg_hdr", 1.0f) >= 0.5f)) return 0;   /* (RC21e) tune lsg_hdr (live, default 1; 0 = RC21d): the same in HDR, only the Lossless + Guard engine */
  float v = tune_num("lsg_hud", 1.0f);
  if (v >= 1.5f) return 0x1000u;
  return v >= 0.5f && ((g_lp == &LG50 && (g_set.modo == 8 || g_set.modo == 6)) || (g_lp == &EXL && (g_cb_guard == 1 || g_cb_var >= 2))) ? 0x1000u : 0u;   /* (RC14) + MihawkGen sync (its full Guard + lsg_hud, as asked); the standalone MihawkGen + Guard stays as it was */   /* (RC13) on in the Lossless + Guard engine too */   /* (RC12) + the Guard inside the combo */   /* (RC12) + the Guard inside the combo */
}
static uint32_t want_kind(void) { if (drv_lossless()) return 8u;
  if (g_set.modo == 10) return g_hdr_now ? 9u : 12u;   /* test modes 10-13: SDR only */
  if (g_set.modo == 11) return g_hdr_now ? 9u : 12u;
  if (g_set.modo == 12) return g_hdr_now ? 9u : 14u;
  if (g_set.modo == 13) return g_hdr_now ? 9u : 13u;
  if (g_set.modo == 9) return g_hdr_now ? 9u : 11u;   /* test: camera warp */
  if (g_set.modo == 8) return 10u;   /* XRS also in HDR: the vectors come from the copy made in the game's list */
  if (!g_has_lsfg) return g_set.modo == 7 ? 9u : 0u;
  return g_set.modo == 7 ? 9u : g_set.modo == 6 ? 8u : g_set.modo == 5 ? 7u : g_set.modo == 4 ? 5u : g_set.modo == 3 ? 6u : g_set.modo == 2 ? 4u : g_set.modo == 1 ? 1u + (uint32_t)g_set.fluxo : 0u; }
/* (RC21e) tune ls_hdr_vet (live, default 1; 0 = RC21d), only Lossless + Guard in HDR at 4K: 1 = the Guard with the game's vectors and the user's
 * image fixes, as in SDR. In HDR the game reuses the vector texture's memory before the frame ends (measured 30/11: roughness 13.7 in
 * HDR, 0.18 in SDR), and the Guard that followed those vectors was snow on the whole screen. XRS reads a copy made inside the game's
 * list; here the same copy goes to the end of the Lossless area, which grows to the size of the XRS one (94 MiB) while the key is on.
 * 0 = nothing changes: same memory, no copy, Guard without vectors. A change of the key rebuilds the engine (same pipe_switch). */
#define LSV_TOTAL 0x5e00000ull
static int g_lsv_block, g_lsv_meas;   /* block: the 94 MiB did not fit this session; meas: the Lossless list measures garbage like XRS */
static int g_lsv_area, g_lsv_hold;   /* the current Lossless area has room for the copy; hold: the list has fewer references than usual */
static int lsv_want(uint32_t kind) { return kind == 8u && g_hdr_now && g_set.modo == 6 && g_out_w == 3840u && g_out_h == 2160u && LG50.npasses && LG50.total <= LSV_TOTAL && !g_lsv_block && tune_num("ls_hdr_vet", 1.0f) >= 0.5f; }
static uint64_t lsv_start(void) {   /* first free byte after everything the Lossless pipe uses */
  uint64_t e = LG50.off_tables + 2ULL * LP_NVAR * LG50.npasses * (uint64_t)LG50.table_sz;
  for (uint32_t i = 0; i < LG50.nimages; i++) { uint64_t q = LG50.off_images + LG50.images[i].off + (uint64_t)LG50.images[i].size; if (q > e) e = q; }
  uint64_t c = LG50.off_scratch + (uint64_t)LG50.scr_waves * LG50.scr_wave; if (LG50.scr_waves && c > e) e = c;
  return (e + 0xffff) & ~0xffffULL; }
/* Before every upload of the Lossless pipe: area on = its counter passes use the XRS kernels (lsv_graft, lgmenu.h), which also count
 * the invalid vectors; area off = the pack's own kernels, as before. */
static void lsv_set(FILE *f, uint32_t kind) {
  g_lsv_area = lsv_want(kind); g_lsv_hold = 0; g_lsv_meas = 0; char why[96] = "";
  if (g_lsv_area) g_lsv_meas = lsv_graft(1, why, sizeof why); else if (LG50.npasses) lsv_graft(0, why, sizeof why);
  if (kind == 8u && g_hdr_now) fprintf(f, "ls_hdr_vet: %s%s%s\n", g_lsv_area ? "94 MiB com a area da copia dos vetores; medida do lixo: " : g_lsv_block ? "desligado (a memoria maior nao coube)" : "desligado (como a RC21d)", why, ""); }
static uint64_t kind_size(uint32_t kind) { return kind ? LP_PIPES[kind - 1]->total : MP_OFF_TOTAL; }
/* Space left in the game's list each frame (frames are skipped when it runs out). */
static int g_cb_logged;
static void space_report(FILE *f, struct mh_state *s) {
  fprintf(f, "espaco na lista (palavras): minimo=%u pulados=%lu margem=%u pedidos=%u ok=%u\n  por faixa de 1024:", s->sp_min, s->skip_space, s->margin, s->grow_calls, s->grow_ok);
  for (int i = 0; i < 16; i++) fprintf(f, " %u", s->sp_hist[i]);
  fprintf(f, "\n");
  if (s->cb_dumped && !g_cb_logged) {
    g_cb_logged = 1; fprintf(f, "estrutura da lista:");
    for (int i = 0; i < 16; i++) fprintf(f, " %#lx", s->cb_dump[i]);
    fprintf(f, "\n");
  }
}

/* Scans the game's memory for the descriptors (T#) of the motion-vector (16_16_FLOAT) and depth
 * (32_FLOAT, Z array) textures of screen size; keeps the most referenced of each. */
static uint64_t g_dp_good;   /* depth that has shown content with the game running: locked (never changes again) */
#define DP_KNOWN 0x105e820000ULL   /* the in-game depth texture (same address every session; the other one belongs to the menu) */
/* HUD layer in native 1440p (from thegl0w) */
#define HUD_KNOWN_NAT 0xfbe7460000ULL
/* Each chosen texture must lie inside the game's mapped memory (consecutive vmmap entries): a stale
 * descriptor whose memory is no longer mapped hangs the GPU. One that is not covered is dropped (from thegl0w). */
static int vm_covers(pid_t pid, uint64_t a, uint64_t len) {   /* 1 covered, 0 not, -1 unknown */
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid}; size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0)) return -1;
  sz = sz * 4 / 3; char *map = malloc(sz); if (!map) return -1;
  if (sysctl(mib, 4, map, &sz, NULL, 0)) { free(map); return -1; }
  uint64_t end = a + len;
  for (int hop = 0; hop < 256 && a < end; hop++) {
    int adv = 0;
    for (char *p = map; p < map + sz;) {
      struct kinfo_vmentry *e = (struct kinfo_vmentry *)p; if (e->kve_structsize <= 0) break; p += e->kve_structsize;
      if (a >= e->kve_start && a < e->kve_end) { a = e->kve_end; adv = 1; break; }
    }
    if (!adv) break;
  }
  free(map); return a >= end;
}
static int ext_mapped(pid_t pid, FILE *f, int e) {
  if (!g_ext_addr[e]) return 1;
  uint64_t bpp = (e >= 2 && e <= 5 && g_ext_fmt[e] == 71) ? 8 : 4, len = ((uint64_t)g_ext_w[e] * g_ext_h[e] * bpp + 0xffff) & ~0xffffULL;
  int r = vm_covers(pid, g_ext_addr[e], len), rm = 1;
  uint64_t meta = (uint64_t)(g_ext_desc[e][7] & 0x00ffffffu) << 16;   /* compression metadata (descriptor word 7) */
  if (meta) rm = vm_covers(pid, meta, 0x10000);
  if (rm == 0) fprintf(f, "  textura %d %#lx: metadados %#lx fora da memoria mapeada (so aviso)\n", e, g_ext_addr[e], meta);
  if (r == 0) { fprintf(f, "  textura %d %#lx (%ux%u) fora da memoria mapeada do jogo: descartada\n", e, g_ext_addr[e], g_ext_w[e], g_ext_h[e]); return 0; }
  return 1;
}
struct ext_c { uint64_t base; uint32_t fmt, sw, w, h, n, d[8]; };
#if defined(LPZ_CAPFULL) || defined(LPZ_TEST_CODE)   /* dcbdump in test builds (read-only) */
/* Read-only: copies to /data/lpz the memory where the game builds its GPU command lists, for offline study.
 * Trigger: file /data/lpz/dcbdump (empty = region of the flip list; or hex addresses, one per line). */
static void dcb_dump(pid_t pid, FILE *f, struct mh_state *s) {
  uint64_t want[8]; int nw = 0; char ln[64];
  FILE *q = fopen("/data/lpz/dcbdump", "r");
  while (q && nw < 8 && fgets(ln, sizeof ln, q)) { uint64_t a = strtoull(ln, NULL, 16); if (a) want[nw++] = a; }
  if (q) fclose(q);
  remove("/data/lpz/dcbdump");
  if (!nw && s->cb_dumped) want[nw++] = s->cb_dump[0];
  fprintf(f, "dcbdump: %d enderecos, lista da troca %#lx..%#lx\n", nw, s->cb_dump[0], s->cb_dump[3]);
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid}; size_t sz = 0;
  if (!nw || sysctl(mib, 4, NULL, &sz, NULL, 0)) return;
  sz = sz * 4 / 3; char *map = malloc(sz);
  if (!map || sysctl(mib, 4, map, &sz, NULL, 0)) { free(map); return; }
  FILE *mf = fopen("/data/lpz/dcb_map.txt", "w");
  const uint32_t CH = 1 << 20; uint8_t *buf = malloc(CH);
  for (char *p = map; p < map + sz;) {
    struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
    if (e->kve_structsize <= 0) break;
    p += e->kve_structsize;
    if (mf) fprintf(mf, "%#lx %#lx %x %d\n", (unsigned long)e->kve_start, (unsigned long)e->kve_end, e->kve_protection, e->kve_type);
    for (int k = 0; k < nw && buf; k++) {
      if (want[k] < e->kve_start || want[k] >= e->kve_end) continue;
      uint64_t len = e->kve_end - e->kve_start, a0 = e->kve_start;
      if (len > (128ULL << 20)) { a0 = want[k] > (64ULL << 20) + e->kve_start ? want[k] - (64ULL << 20) : e->kve_start; len = (128ULL << 20); if (a0 + len > e->kve_end) len = e->kve_end - a0; }
      char nm[64]; snprintf(nm, sizeof nm, "/data/lpz/dcb_%lx.bin", (unsigned long)a0);
      FILE *o = fopen(nm, "wb"); uint64_t done = 0;
      for (uint64_t off = 0; o && off < len; off += CH) {
        uint32_t n = len - off < CH ? (uint32_t)(len - off) : CH;
        if (kernel_proc_copyout(pid, a0 + off, buf, n)) memset(buf, 0xEE, n);
        fwrite(buf, 1, n, o); done += n; usleep(1000);
      }
      if (o) fclose(o);
      fprintf(f, "dcbdump: %#lx -> %s (%lu bytes, regiao %#lx..%#lx prot %x)\n", (unsigned long)want[k], nm, (unsigned long)done, (unsigned long)e->kve_start, (unsigned long)e->kve_end, e->kve_protection);
    }
  }
  if (mf) fclose(mf);
  free(buf); free(map);
}
#endif
/* (79 rapido) where the descriptors of the chosen textures were seen in the last scan: 1 MiB chunk + its map region */
#define XH_MAX 4096
static uint64_t g_xh_ca[XH_MAX], g_xh_base[XH_MAX], g_xh_rs[XH_MAX], g_xh_re[XH_MAX]; static int g_xh_n;
static uint64_t g_scan_bytes; static uint32_t g_scan_ms;   /* last scan: bytes read and time */
static uint64_t g_full_bytes = 1700ULL << 20;              /* last full scan */
static uint64_t mono_ms(void) { struct timespec q; clock_gettime(CLOCK_MONOTONIC, &q); return (uint64_t)q.tv_sec * 1000 + q.tv_nsec / 1000000; }
/* (RC4) percent of pixels with alpha 0 in an RGBA8 texture of the game, from 16 reads of 256 bytes spread over its memory (the
 * tiling only moves pixels around, each 4-byte word is one pixel). A read that fails counts as opaque (-> not the HUD layer). */
static int hud_alpha0_pct(pid_t pid, uint64_t base, uint32_t w, uint32_t h) {
  uint64_t sz = (uint64_t)w * h * 4; uint32_t px[64]; int z = 0, n = 0;
  for (int i = 0; i < 16; i++) { uint64_t o = (sz / 16) * (uint64_t)i + sz / 32; o &= ~255ULL;
    if (kernel_proc_copyout(pid, base + o, px, sizeof px)) { n += 64; continue; }
    for (int q = 0; q < 64; q++) { n++; if ((px[q] >> 24) == 0) z++; } }
  return n ? z * 100 / n : 0;
}
/* (RC8) native HUD layer, measured on the GPU and PROVEN by position. RC7 picked 0x10c03c0000 by coverage alone (9.7%): it is
 * a foliage/alpha buffer, and pasting it put 16x16 blocks on palms, poles and wires. Now vg_sync_hudm (native kernels) also
 * counts the blocks with layer content inside the HUD zones (4K design space: top-left bars, top-right money, bottom-left
 * minimap) and outside (EXT 201/202) and ORs a 24x14 map (EXT 204..214). A layer is the HUD only with coverage 0.5..8% of the
 * blocks AND >= 80% of its blocks inside the zones; none = no layer (the HUD ghost stays, nothing worse).
 * Candidates: RGBA8 (fmt 56) of the output size reading >= 50% transparent, and any 3840x2160 one (the UI is laid out in 4K
 * design space; the kernels read the layer scaled by its width, UITF). Every 5 s the next unmeasured one is bound for one
 * window (lists rebuilt); after all, the best proven one is bound, else none. Tune "hud_cand": 0 auto, -1 none, N = force the
 * Nth logged candidate (live). Log every 30 s per candidate: coverage, % in the zones and the map ('#' = HUD block). */
#define HUD_NC 8
static struct ext_c g_hud_c[HUD_NC]; static int g_hud_nc, g_hud_pm[HUD_NC], g_hud_in[HUD_NC], g_hud_out[HUD_NC], g_hud_cnt;
static uint32_t g_hud_map[HUD_NC][11]; static uint64_t g_hud_pick;
static int sy_out4k(void) { return g_ex_src == &EX; }   /* (RC15) the sync pipes (syncmg.h) exist for the 4K output only */
static int hud_ext_img(void) { if (!g_lp) return -1; for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) return (int)i; return -1; }
static int hud_mask_pm(pid_t pid) {   /* per mille of HUD blocks in the hudm output now; -1 = no image / read failed */
  if (!g_lp) return -1;
  uint32_t mw = (g_out_w + 15) / 16, mh = (g_out_h + 15) / 16; int ii = -1;
  for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == mw && g_lp->images[i].h == mh && g_lp->images[i].fmt == 56) { ii = (int)i; break; }
  uint32_t nb = ((mw + 127) / 128) * ((mh + 127) / 128);   /* 64 KiB blocks of 128x128 (the swizzle only moves pixels inside a block; padding stays 0) */
  if (ii < 0 || nb > 4) return -1;
  static uint32_t b[1024]; long n = 0;
  for (uint32_t k = 0; k < 16 * nb; k++) { if (kernel_proc_copyout(pid, lp_img_addr(ii) + (uint64_t)k * 4096, b, 4096)) return -1;
    for (int q = 0; q < 1024; q++) if ((b[q] & 0xffu) >= 128u) n++; }
  return (int)(n * 1000 / (mw * mh));
}
static int hud_ok(int j) { int t = g_hud_in[j] + g_hud_out[j]; return g_hud_pm[j] >= 5 && g_hud_pm[j] <= 80 && t > 0 && g_hud_in[j] * 100 >= 80 * t; }
static int hud_cand_set(pid_t pid, FILE *f, const struct ext_c *c, int nc, uint32_t hw, uint32_t hh) {   /* from a full scan */
  struct ext_c nw[HUD_NC]; int nn = 0; char why[480]; int wl = 0; why[0] = 0;
  for (int pass = 0; pass < 2; pass++) for (int j = 0; j < nc && nn < HUD_NC; j++) {
    uint32_t w = pass ? 3840u : hw, h = pass ? 2160u : hh; if (pass && hw == 3840u) break;
    if (c[j].fmt != 56 || c[j].w != w || c[j].h != h || c[j].n < 2) continue;
    if (c[j].base == g_game[0] || c[j].base == g_game[1] || c[j].base == g_gen) continue;
    int a0 = hud_alpha0_pct(pid, c[j].base, c[j].w, c[j].h), take = pass || a0 >= 50;
    if (wl < 440) wl += snprintf(why + wl, sizeof why - wl, " %s%d=%#lx %ux%u alfa0 %d%%;", take ? "" : "x", take ? nn + 1 : 0, c[j].base, w, h, a0);
    if (take) nw[nn++] = c[j];
  }
  int same = nn == g_hud_nc; for (int j = 0; same && j < nn; j++) same = nw[j].base == g_hud_c[j].base;
  if (!same) { memcpy(g_hud_c, nw, sizeof nw); g_hud_nc = nn; for (int j = 0; j < HUD_NC; j++) { g_hud_pm[j] = -1; g_hud_in[j] = g_hud_out[j] = 0; memset(g_hud_map[j], 0, 44); } }
  int k = -1; for (int j = 0; j < g_hud_nc; j++) if (g_hud_c[j].base == g_hud_pick && hud_ok(j)) k = j;
  fprintf(f, "  camada do HUD (nativo %ux%u): %d candidatas (x = fora), ligada %#lx |%s\n", hw, hh, g_hud_nc, k >= 0 ? g_hud_c[k].base : 0, why);
  return k;   /* -1: no layer now; hud_live_tick measures the candidates one by one in game */
}
static void hud_bind(int k) {
  if (k < 0) { g_ext_addr[2] = 0; g_ext_w[2] = g_ext_h[2] = 0; return; }
  const struct ext_c *q = &g_hud_c[k];
  g_ext_addr[2] = q->base; g_ext_w[2] = q->w; g_ext_h[2] = q->h; g_ext_sw[2] = q->sw; g_ext_fmt[2] = q->fmt; g_ext_n[2] = q->n;
  for (int i = 0; i < 8; i++) g_ext_desc[2][i] = q->d[i];
}
/* (RC9) player protection (tune prota, default 1): every loop pass, the union of the player boxes of the rigid detector (same test as
 * rg_comp's prota(): tall, reaching the lower quarter, crossing 30..70% of the width) + a margin goes to EXT[218..220] (x0|y0<<16,
 * x1|y1<<16 in output px, tag 'PROT'); mbl2/mbl2r, rg_fsh, rg_sol and the combo keep the base XRS output inside it. Tag 0 = no box.
 * Every 30 s: the protected % of the screen. */
/* (RC9) combo vehicle ramp: EXT[228] (float) scales every XRS pixel of the Lossless combo (cb_f2). In a vehicle it ramps 1 -> 0
 * (combo_rampa_in s, default 0.4), out of it 0 -> 1 (combo_rampa_out, 0.6) only after the game camera (0xDC26970, forward vector)
 * has been steady for 0.3 s. Vehicle signal: tune combo_veic (0 on foot, 1 in a vehicle) until a game-memory flag is found. */
static int lat_mode(void) { if (g_lp && g_lp == &LG50 && g_set.modo == 6) return 5;   /* (RC13) the Lossless + Guard engine, same measure */
  if (g_lp && IS_MG(g_lp) && g_set.modo == 7) return 7;   /* (RC14) any output size, with or without the big menu (MGM) */   /* (RC14) the MihawkGen + Guard engine (standalone) */
  return g_set.modo != 8 || !g_lp ? -1 : g_lp == &EXL ? (g_cb_var == 3 ? 8 : g_cb_var == 2 ? 6 : (g_cb_var ? 3 : 1) + g_cb_veh) : g_lp == &EXB ? 0 : -1; }   /* (RC14) 6 = MihawkGen sync */   /* (RC12) 3/4 = combo with MihawkGen (FSR dropped) */
static float g_cb_w = 1.0f;   /* (RC10) on-foot weight of the combo: 1 = all XRS (the flow pipe can go), 0 = driving (flow + HUD zones) */
static void combo_ramp_tick(pid_t pid, FILE *f, int t) {
  static float w = 1.0f, fw[3]; static double tl = 0, ts = 0, ta = 0; static int veh = -1, logged = -1;
  g_cb_veh = tune_num("combo_veic", 0.0f) >= 0.5f;
  if (g_lp != &EXL && !g_fsr_full) { w = g_cb_w = 1.0f; ta = 0; return; }
  int ei = hud_ext_img(); if (ei < 0) return;
  struct timespec ns; clock_gettime(CLOCK_MONOTONIC, &ns); double now = ns.tv_sec + ns.tv_nsec * 1e-9, dt = tl > 0 ? now - tl : 0; tl = now;
  if (dt > 0.25) dt = 0.25;
  float cam[16]; int steady = 0;
  if (!kernel_proc_copyout(pid, 0xDC26970ULL, cam, sizeof cam)) {
    float d = fabsf(cam[4] - fw[0]) + fabsf(cam[5] - fw[1]) + fabsf(cam[6] - fw[2]); fw[0] = cam[4]; fw[1] = cam[5]; fw[2] = cam[6];
    if (d > 0.01f) ts = now; steady = now - ts >= 0.3; }
  int v = tune_num("combo_veic", 0.0f) >= 0.5f; g_cb_veh = v;
  if (tune_num("combo_ape", 0.0f) < 0.5f) {   /* (RC11) default: the combo exactly as approved (mask everywhere, on foot too); the
                                                * on-foot pure-XRS ramp of RC10 only with tune combo_ape 1 */
    static int told = -1; if (told != 0) { told = 0; fprintf(f, "t=%d combo: mascara do combo em todo lugar (combo_ape 0; a pe = XRS puro so com combo_ape 1)\n", t); }
    w = g_cb_w = 0.0f; ta = 0; veh = -1; { float iw = 1.0f; kernel_proc_copyin(pid, &iw, lp_img_addr(ei) + 228 * 4, 4); } return; }
  if (v != veh) { veh = v; fprintf(f, "t=%d combo: %s\n", t, v ? "dirigindo -> Lossless (+ zonas do HUD no XRS)" : "a pe -> XRS puro (rampa apos a camera parar 0,3 s, depois o Lossless sai)"); }
  float ri = tune_num("combo_rampa_in", tune_num("combo_rampa", 0.4f)), ro = tune_num("combo_rampa_out", 0.6f);
  if (ta <= 0) ta = now;   /* (RC10) the flow runs hidden (all XRS) for 0.3 s (~9 generated frames) before it is shown */
  if (v && now - ta < 0.3) { }
  else if (v) w = ri > 0.01f ? fmaxf(0.0f, w - (float)dt / ri) : 0.0f;
  else if (steady || w > 0.0f) w = ro > 0.01f ? fminf(1.0f, w + (float)dt / ro) : 1.0f;
  g_cb_w = w; { float iw = 1.0f - w; kernel_proc_copyin(pid, &iw, lp_img_addr(ei) + 228 * 4, 4); }   /* stored as 1 - w */
  int st = w <= 0.0f ? 0 : w >= 1.0f ? 2 : 1; if (st != logged) { logged = st; fprintf(f, "t=%d combo: rampa w=%.2f%s\n", t, w, st == 1 ? " (mudando)" : ""); }
}
/* (RC10) vehicle signal probe (read-only, normal build): every 10 s and whenever "Player state" (combo_veic) is toggled, the
 * camera target (camera director 0xEBC6D38 + 0x130, as cam_dump's +0x870 from director - 0x740), its first 16 bytes (type) and
 * two float triples of the target (+0x1c0, +0x6c0, candidates for its position) with their distance to the game camera. */
static void veh_probe(pid_t pid, FILE *f, int t) {
  static int tl = -100, vp = -1; int v = tune_num("combo_veic", 0.0f) >= 0.5f;
  if (t - tl < 10 && v == vp) return; tl = t; vp = v;
  uint64_t dirp = 0, tgt = 0; uint32_t h[4] = {0}; float a[3] = {0}, b[3] = {0}, c[16] = {0};
  if (kernel_proc_copyout(pid, 0xEBC6D38ULL, &dirp, 8) || dirp <= 0x10000) { fprintf(f, "t=%d veiculo? sem diretor da camera\n", t); return; }
  kernel_proc_copyout(pid, dirp + 0x130, &tgt, 8); kernel_proc_copyout(pid, 0xDC26970ULL, c, sizeof c);
  if (tgt > 0x10000) { kernel_proc_copyout(pid, tgt, h, 16); kernel_proc_copyout(pid, tgt + 0x1c0, a, 12); kernel_proc_copyout(pid, tgt + 0x6c0, b, 12); }
  float da = sqrtf((a[0] - c[12]) * (a[0] - c[12]) + (a[1] - c[13]) * (a[1] - c[13]) + (a[2] - c[14]) * (a[2] - c[14]));
  float db = sqrtf((b[0] - c[12]) * (b[0] - c[12]) + (b[1] - c[13]) * (b[1] - c[13]) + (b[2] - c[14]) * (b[2] - c[14]));
  fprintf(f, "t=%d veiculo? estado manual=%s alvo=%#lx tipo=%08x %08x %08x %08x | +1c0 %.2f %.2f %.2f (d %.2f) | +6c0 %.2f %.2f %.2f (d %.2f) | cam %.2f %.2f %.2f celula %u\n",
          t, v ? "DIRIGINDO" : "A PE", tgt, h[0], h[1], h[2], h[3], a[0], a[1], a[2], da, b[0], b[1], b[2], db, c[12], c[13], c[14], *(uint32_t *)&c[15]);
}
static void prota_log(pid_t pid, FILE *f, int t) {
  static int tl = -100, had = -1; static uint32_t prev[3] = {1, 1, 1};
  if (!g_lp || g_lp->nimages <= 58 || g_lp->images[58].w != 65536u) return;
  int ei = hud_ext_img(); if (ei < 0) return;
  uint32_t r[64 + 16 * 8], w[3] = {0, 0, 0}; float QW = (float)(g_out_w / 4), QH = (float)((g_out_h + 3) / 4), a = 0; uint32_t n = 0; int np = 0;
  if (g_prota && !kernel_proc_copyout(pid, lp_img_addr(58), r, sizeof r)) {
    n = r[7] < 8 ? r[7] : 8; float u[4] = {1e9f, 1e9f, -1e9f, -1e9f};
    for (uint32_t k = 0; k < n; k++) { float b[4]; memcpy(b, &r[64 + 16 * k + 7], 16);
      if (b[3] - b[1] + 1 >= 0.25f * QH && b[3] >= 0.75f * QH && b[2] >= 0.3f * QW && b[0] <= 0.7f * QW) { np++; a += (b[2] - b[0] + 1) * (b[3] - b[1] + 1);
        u[0] = fminf(u[0], b[0]); u[1] = fminf(u[1], b[1]); u[2] = fmaxf(u[2], b[2] + 1); u[3] = fmaxf(u[3], b[3] + 1); } }
    if (np) { float m = 0.02f * QW;   /* margin: the box is read once per loop pass, the player moves between reads */
      int x0 = (int)(4 * fmaxf(u[0] - m, 0)), y0 = (int)(4 * fmaxf(u[1] - m, 0)), x1 = (int)(4 * fminf(u[2] + m, QW)), y1 = (int)(4 * fminf(u[3] + m, QH));
      w[0] = (uint32_t)x0 | (uint32_t)y0 << 16; w[1] = (uint32_t)x1 | (uint32_t)y1 << 16; w[2] = 0x50524F54u; } }
  static int tw = -100; if (memcmp(w, prev, sizeof w) || t != tw) { tw = t;   /* once per second too: a new upload clears EXT */ kernel_proc_copyin(pid, w, lp_img_addr(ei) + 218 * 4, sizeof w); memcpy(prev, w, sizeof w); }
  g_prota_np = g_prota ? np : -1;
  if (t - tl >= 30 || (had >= 0 && had != (np > 0) && t - tl >= 5)) { tl = t; had = np > 0;
    fprintf(f, "t=%d prota: %s, %u caixas de carro, %d protegida(s), %.1f%% da tela\n", t, g_prota ? "ligada" : "desligada", n, np, QW * QH > 0 ? 100.0f * a / (QW * QH) : 0.0f); }
}
/* every 5 s in game (native). 1 = the binding changed: rebuild the lists */
static int hud_live_tick(pid_t pid, FILE *f, int t) {
  static int t_last = -100, t_log = -100, t_none = -1000, t_bind = -100, ov_prev = 0;
  float ovf = tune_num("hud_cand", 0.0f); int ov = (int)(ovf + (ovf < 0 ? -0.5f : 0.5f)); if (ov < -1 || ov > g_hud_nc) ov = 0;
  if (!g_hud_nc || (t - t_last < 5 && ov == ov_prev)) return 0; t_last = t;
  int cur = -1; for (int j = 0; j < g_hud_nc; j++) if (g_ext_addr[2] && g_hud_c[j].base == g_ext_addr[2]) cur = j;
  int ei = hud_ext_img();
  if (cur >= 0 && t - t_bind >= 4 && ei >= 0) {   /* the window of the bound candidate: mask + zone counters */
    uint32_t z[14]; int pm = hud_mask_pm(pid);
    if (pm >= 0 && !kernel_proc_copyout(pid, lp_img_addr(ei) + 201 * 4, z, sizeof z)) {
      g_hud_pm[cur] = pm; g_hud_in[cur] = (int)z[0]; g_hud_out[cur] = (int)z[1]; memcpy(g_hud_map[cur], z + 3, 44); } }
  if (ei >= 0) { static const uint32_t zz[14]; kernel_proc_copyin(pid, zz, lp_img_addr(ei) + 201 * 4, sizeof zz); }   /* new window */
  int to;
  if (ov != 0) to = ov > 0 ? ov - 1 : -1;
  else {
    int nxt = -1; for (int j = 0; j < g_hud_nc && nxt < 0; j++) if (g_hud_pm[j] < 0) nxt = j;
    int best = -1; for (int j = 0; j < g_hud_nc; j++) if (hud_ok(j) && (best < 0 || g_hud_in[j] * (g_hud_in[best] + g_hud_out[best]) > g_hud_in[best] * (g_hud_in[j] + g_hud_out[j]))) best = j;
    if (best >= 0) g_hud_pick = g_hud_c[best].base;
    if (nxt < 0 && best < 0 && !g_hud_pick && t - t_none >= 60) { t_none = t; for (int j = 0; j < g_hud_nc; j++) g_hud_pm[j] = -1; nxt = 0; }   /* HUD hidden while measuring: again */
    int pk = -1; for (int j = 0; j < g_hud_nc; j++) if (g_hud_c[j].base == g_hud_pick) pk = j;
    to = nxt >= 0 ? nxt : pk;   /* pk stays even if a later window had the HUD hidden */
  }
  if (t - t_log >= 30 || to != cur || ov != ov_prev) { t_log = t;
    fprintf(f, "t=%d camada do HUD (hud_cand %d): ligada %d, escolhida %#lx, vai para %d\n", t, ov, cur + 1, g_hud_pick, to + 1);
    for (int j = 0; j < g_hud_nc; j++) { int tt = g_hud_in[j] + g_hud_out[j]; char m[24 * 14 + 16]; int n = 0;
      for (int y = 0; y < 14; y++) { for (int x = 0; x < 24; x++) { int b = y * 24 + x; m[n++] = (g_hud_map[j][b >> 5] >> (b & 31)) & 1u ? '#' : '.'; } if (y < 13) m[n++] = '/'; } m[n] = 0;
      fprintf(f, "  %d %#lx %ux%u: cobertura %s%d.%d%%, nas zonas %d%%%s | %s\n", j + 1, g_hud_c[j].base, g_hud_c[j].w, g_hud_c[j].h, g_hud_pm[j] < 0 ? "?" : "",
              g_hud_pm[j] < 0 ? 0 : g_hud_pm[j] / 10, g_hud_pm[j] < 0 ? 0 : g_hud_pm[j] % 10, tt ? g_hud_in[j] * 100 / tt : 0, hud_ok(j) ? " = HUD" : "", m); } }
  ov_prev = ov;
  if (to == cur) return 0;
  hud_bind(to); t_bind = t; g_hud_cnt++; return 1;
}
static int ext_scan_core(pid_t pid, FILE *f, const uint64_t (*rg)[2], int nrg) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid}; size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0)) return 0;
  sz = sz * 4 / 3; char *map = malloc(sz);
  if (!map || sysctl(mib, 4, map, &sz, NULL, 0)) { free(map); return 0; }
  static struct ext_c c[256]; int nc = 0;
  static struct { uint64_t base; uint32_t fmt, sw, w, h, w6, w7, n; } x[768]; int nx = 0;   /* diagnostic: everything at render size */
  const uint32_t CH = 1 << 20; uint8_t *buf = malloc(CH);
  time_t t0 = time(NULL); uint64_t total = 0, ms0 = mono_ms(); g_xh_n = 0;
  for (char *p = map; buf && p < map + sz;) {
    struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
    if (e->kve_structsize <= 0) break;
    p += e->kve_structsize;
    uint64_t len = e->kve_end - e->kve_start;
    if (!(e->kve_protection & 1) || len > (2ULL << 30) || e->kve_start < 0x1000000000ULL || e->kve_start >= 0x1100000000ULL) continue;
    for (uint64_t off = 0; off < len; off += CH) {
      uint32_t n = len - off < CH ? (uint32_t)(len - off) : CH;
      uint64_t ca = e->kve_start + off;
      if (nrg) { int in = 0; for (int r = 0; r < nrg && !in; r++) in = ca < rg[r][1] && ca + n > rg[r][0]; if (!in) continue; }   /* short scan: only the chunks inside the ranges */
      if (kernel_proc_copyout(pid, ca, buf, n)) break;
      total += n;
      const uint32_t *wv = (const uint32_t *)buf;
      for (uint32_t i = 0; i + 8 <= n / 4; i++) {
        uint32_t w1 = wv[i + 1], w2 = wv[i + 2], w3 = wv[i + 3];
        if ((w3 >> 28) != 9) continue;
        uint32_t fmt = (w1 >> 20) & 0x1ff, sw = (w3 >> 20) & 0x1f;
        { uint32_t xw = ((w2 & 0x3fff) << 2 | w1 >> 30) + 1, xh = ((w2 >> 14) & 0x3fff) + 1;
          if (xw >= 1900 && xw <= 2400 && xh >= 1060 && xh <= 1320) {
            uint64_t xb = ((uint64_t)wv[i] << 8) | ((uint64_t)(w1 & 0xff) << 40); uint32_t x6 = wv[i + 6] & 0x00ff0000u; int j;
            for (j = 0; j < nx; j++) if (x[j].base == xb && x[j].fmt == fmt && x[j].w6 == x6) { x[j].n++; break; }
            if (j == nx && nx < 768) { x[nx].base = xb; x[nx].fmt = fmt; x[nx].sw = sw; x[nx].w = xw; x[nx].h = xh; x[nx].w6 = x6; x[nx].w7 = wv[i + 7]; x[nx].n = 1; nx++; }
          } }
        int col4k = (fmt == 56 || fmt == 50 || fmt == 36 || fmt == 71) && sw == 27;
        if (!((fmt == 29 && sw == 27) || (fmt == 22 && sw == 24) || col4k)) continue;
        uint32_t w = ((w2 & 0x3fff) << 2 | w1 >> 30) + 1, h = ((w2 >> 14) & 0x3fff) + 1;
        if (w < 1280 || h < 720 || w > 3840 || h > 2160 || (long)w * 9 - (long)h * 16 > (long)w / 8 || (long)h * 16 - (long)w * 9 > (long)w / 8) continue;
        uint64_t base = ((uint64_t)wv[i] << 8) | ((uint64_t)(w1 & 0xff) << 40);
        /* Words 6-7 must look like a descriptor: word 6 only bits 16-23 (0x7b0000 / 0x6b0000 / 0x280000), word 7
         * zero or the compression metadata right after the texture (up to 256 MB) (from thegl0w). */
        { uint32_t w6 = wv[i + 6], w7 = wv[i + 7]; uint64_t meta = (uint64_t)(w7 & 0x00ffffffu) << 16;
          if ((w6 & 0xff00ffffu) || (w7 && ((w7 & 0xff000000u) || meta <= base || meta - base > 0x10000000ULL))) continue; }
        { int q = g_xh_n - 1; while (q >= 0 && !(g_xh_ca[q] == ca && g_xh_base[q] == base)) q--;   /* where this descriptor lives */
          if (q < 0 && g_xh_n < XH_MAX) { g_xh_ca[g_xh_n] = ca; g_xh_base[g_xh_n] = base; g_xh_rs[g_xh_n] = e->kve_start; g_xh_re[g_xh_n] = e->kve_end; g_xh_n++; } }
        int j; for (j = 0; j < nc; j++) if (c[j].base == base && c[j].fmt == fmt) { c[j].n++;
          /* The same texture shows up with 2 descriptors (word 6 = 0x7b0000 and 0x6b0000); keep the one with bit 20. */
          if ((wv[i + 6] & 0x00100000u) && !(c[j].d[6] & 0x00100000u)) for (int q = 0; q < 8; q++) c[j].d[q] = wv[i + q];
          break; }
        if (j == nc && nc < 256) { c[nc] = (struct ext_c){base, fmt, sw, w, h, 1, {0}}; for (int q = 0; q < 8; q++) c[nc].d[q] = wv[i + q]; nc++; }
      }
    }
    if (time(NULL) - t0 > 60) break;
  }
  free(buf); free(map);
  if (dev_on("/data/lpz/diag_luz_on")) { g_nlx = 0; for (int j = 0; j < nx && g_nlx < 96; j++) if (x[j].n >= 3) { memcpy(&g_lx[g_nlx], &x[j], sizeof g_lx[0]); g_nlx++; } }
  if (dev_on("/data/lpz/diag_texturas")) {   /* diagnostic: full list */
    for (int j = 0; j < nx; j++) if (x[j].n >= 3) fprintf(f, "  tex base=%#lx fmt=%u sw=%u %ux%u w6=%#x meta=%#x vezes=%u\n", x[j].base, x[j].fmt, x[j].sw, x[j].w, x[j].h, x[j].w6, x[j].w7, x[j].n);
    fprintf(f, "  (texturas no tamanho de render: %d variantes)\n", nx);
  }
  int best[2] = {-1, -1};
  for (int j = 0; j < nc; j++) {   /* sticky choice: the texture in use stays while it still exists (>= 20 references) */
    int e = c[j].fmt == 29 ? 0 : 1;
    if (g_ext_addr[e] && c[j].base == g_ext_addr[e] && c[j].n >= 20) best[e] = -2 - j;
    if (c[j].n >= 3 && !nrg) fprintf(f, "  candidato %s base=%#lx %ux%u sw=%u vezes=%u\n", e ? "profundidade" : "vetores", c[j].base, c[j].w, c[j].h, c[j].sw, c[j].n);
    if (e == 0 && best[0] > -2 && (best[0] < 0 || c[j].n > c[best[0]].n)) best[0] = j;
  }
  if (best[0] <= -2) best[0] = -2 - best[0];
  int stick1 = -1; for (int j = 0; j < nc; j++) if (c[j].fmt == 22 && g_ext_addr[1] && c[j].base == g_ext_addr[1] && c[j].n >= 20) stick1 = j;
  for (int j = 0; j < nc; j++) if (c[j].fmt == 22 && best[0] >= 0 && c[j].w == c[best[0]].w && c[j].h == c[best[0]].h)
    if (best[1] < 0 || c[j].n > c[best[1]].n) best[1] = j;
  if (stick1 >= 0 && best[0] >= 0 && c[stick1].w == c[best[0]].w && c[stick1].h == c[best[0]].h) best[1] = stick1;
  for (int j = 0; j < nc; j++) if (c[j].fmt == 22 && c[j].base == DP_KNOWN && c[j].n >= 3 && best[0] >= 0 && c[j].w == c[best[0]].w && c[j].h == c[best[0]].h) best[1] = j;   /* the known one first */
  for (int j = 0; j < nc; j++) if (g_dp_good && c[j].fmt == 22 && c[j].base == g_dp_good && c[j].n >= 3 && best[0] >= 0 && c[j].w == c[best[0]].w && c[j].h == c[best[0]].h) best[1] = j;
  int alt = -1;   /* the other candidate (the GPU counts content in both; the injector keeps the one that has it) */
  for (int j = 0; j < nc; j++) if (c[j].fmt == 22 && best[1] >= 0 && j != best[1] && c[j].base != c[best[1]].base && c[j].n >= 20 && c[j].w == c[best[1]].w && c[j].h == c[best[1]].h)
    if (alt < 0 || c[j].n > c[alt].n) alt = j;
  g_ext_cnt[0] = best[0] >= 0 ? c[best[0]].n : 0; g_ext_cnt[1] = best[1] >= 0 ? c[best[1]].n : 0;
  /* HUD-less scene candidates: 4K colour textures (not the display buffers), the 4 most referenced */
  uint64_t hud_prev = g_ext_addr[2];   /* the HUD layer already chosen stays if it is still a candidate */
  for (int e = 2; e < 6; e++) g_ext_addr[e] = 0;
  /* native: post/UI and the HUD layer have the output size; otherwise 4K (from thegl0w) */
  const uint32_t hw = g_native ? g_out_w : 3840u, hh = g_native ? g_out_h : 2160u;
  for (int e = 2; e < 6; e++) {
    int bj = -1;
    if (e == 2 && g_native) {   /* native: the scene's own G-buffer textures have more references than the HUD layer, so use the
 * known address, else the previous choice while it exists */
      int prev = -1;
      for (int j = 0; j < nc; j++) {
        if (c[j].fmt != 56 || c[j].w != hw || c[j].h != hh) continue;
        if (c[j].base == HUD_KNOWN_NAT) { bj = j; break; }
        if (hud_prev && c[j].base == hud_prev && c[j].n >= 3) prev = j;
      }
      if (bj < 0) bj = prev;
      /* (RC4) without the known address the old fallback took the most used screen-size RGBA8 texture = a scene G-buffer (RC3
       * 1080p log: 0xfbd8090000, "a mesma de antes" every scan): the generated frame pasted N+1 wherever it had content (blocks
       * on cars, ground, around the character). Now a candidate is the HUD layer only if it reads mostly TRANSPARENT (alpha 0 in
       * >= 75% of 1024 sampled pixels); none = no HUD layer (null image: nothing is pasted). */
      if (bj < 0 || c[bj].base != HUD_KNOWN_NAT) {
        /* (RC7) candidates measured on the GPU (hud_live_tick); the scan binds the current pick or the first to measure */
        int k = hud_cand_set(pid, f, c, nc, hw, hh);
        bj = -1; if (k >= 0) for (int j = 0; j < nc; j++) if (c[j].base == g_hud_c[k].base) { bj = j; break; }
        if (bj < 0) continue;
      }
      else fprintf(f, "  camada do HUD (nativo): %#lx (endereco conhecido)\n", c[bj].base);
    }
    if (bj < 0)
    for (int j = 0; j < nc; j++) {
      if (!(c[j].fmt == 56 || (e > 2 && (c[j].fmt == 50 || c[j].fmt == 36 || c[j].fmt == 71))) || c[j].w != hw || c[j].h != hh) continue;   /* the first (HUD layer) is RGBA8 */
      if (c[j].base == g_game[0] || c[j].base == g_game[1] || c[j].base == g_gen) continue;
      int used = 0; for (int q = 2; q < e; q++) if (g_ext_addr[q] == c[j].base) used = 1;
      if (!used && (bj < 0 || c[j].n > c[bj].n)) bj = j;
      if (e == 2 && hud_prev && c[j].base == hud_prev && c[j].fmt == 56) { bj = j; break; }   /* in the map screen the most used one is the map's */
    }
    if (bj < 0) break;
    g_ext_addr[e] = c[bj].base; g_ext_w[e] = c[bj].w; g_ext_h[e] = c[bj].h; g_ext_sw[e] = c[bj].sw; g_ext_fmt[e] = c[bj].fmt; g_ext_n[e] = c[bj].n;
    for (int q = 0; q < 8; q++) g_ext_desc[e][q] = c[bj].d[q];
    if (!nrg) fprintf(f, "  cena sem HUD? candidata %d: %#lx formato %u vezes %u\n", e - 2, c[bj].base, c[bj].fmt, c[bj].n);
  }
  g_scan_bytes = total; g_scan_ms = (uint32_t)(mono_ms() - ms0); if (!nrg) g_full_bytes = total ? total : g_full_bytes;
  if (!nrg) fprintf(f, "varredura: %.0f MiB em %ld s (%u ms, completa)\n", total / 1048576.0, (long)(time(NULL) - t0), g_scan_ms);
  for (int e = 0; e < 2; e++) if (best[e] >= 0) {
    g_ext_addr[e] = c[best[e]].base; g_ext_w[e] = c[best[e]].w; g_ext_h[e] = c[best[e]].h; g_ext_sw[e] = c[best[e]].sw;
    for (int q = 0; q < 8; q++) g_ext_desc[e][q] = c[best[e]].d[q];
    if (!nrg) { fprintf(f, "  descritor:"); for (int q = 0; q < 8; q++) fprintf(f, " %08x", g_ext_desc[e][q]); fprintf(f, "\n"); }
    if (e == 0) {   /* HDR diagnostic: the same vector texture read in 2 other ways (capture only) */
      for (int v = 7; v <= 8; v++) { g_ext_addr[v] = g_ext_addr[0]; g_ext_w[v] = g_ext_w[0]; g_ext_h[v] = g_ext_h[0]; g_ext_sw[v] = g_ext_sw[0]; memcpy(g_ext_desc[v], g_ext_desc[0], sizeof g_ext_desc[0]); }
      g_ext_desc[7][6] &= 0x000fffffu; g_ext_desc[7][7] = 0;     /* 7: raw - no compression (bits 20-23 and metadata address cleared) */
      g_ext_desc[8][6] &= ~0x00100000u;                          /* 8: compressed, without bit 20 (the 0x6b descriptor) */
    }
    if (!nrg) fprintf(f, "escolhido %s: %#lx %ux%u\n", e ? "profundidade" : "vetores", g_ext_addr[e], g_ext_w[e], g_ext_h[e]);
  }
  g_ext_addr[6] = 0;
  if (alt >= 0) { g_ext_addr[6] = c[alt].base; g_ext_w[6] = c[alt].w; g_ext_h[6] = c[alt].h; g_ext_sw[6] = c[alt].sw; for (int q = 0; q < 8; q++) g_ext_desc[6][q] = c[alt].d[q];
                  if (!nrg) fprintf(f, "  outra candidata a profundidade: %#lx\n", g_ext_addr[6]); }
  if (g_native) {   /* calibration: the game's own display buffer must show up as mapped, else vmmap does not list GPU memory */
    int cal = g_game[0] ? vm_covers(pid, g_game[0], (uint64_t)g_out_w * g_out_h * 4) : -1, bad = 0;
    if (cal != 1) fprintf(f, "  conferencia da memoria: o buffer de tela %#lx nao aparece no mapa (%d): conferencia desligada\n", g_game[0], cal);
    else {
      for (int e = 0; e <= 6; e++) if (!ext_mapped(pid, f, e)) { g_ext_addr[e] = 0; if (!e) g_ext_addr[7] = g_ext_addr[8] = 0; if (e < 2) { g_ext_cnt[e] = 0; best[e] = -1; } bad++; }
      fprintf(f, "  texturas conferidas na memoria mapeada: %s\n", bad ? "alguma descartada" : "todas ok");
    }
  }
  return best[0] >= 0 || best[1] >= 0;
}
/* (79 rapido) Fast texture search. tune "rapido 1" (embedded default; 0 = the old behaviour, live):
 *  - the last good result (vectors, depth, HUD layer, other depth: addresses + descriptors) and the ranges where their
 *    descriptors were seen are kept in memory and in /data/lpz/xrs_busca_<hdr>_<res>.txt (next session);
 *  - every search first reads only those ranges (+-32 MiB), then their whole map regions; the short result is
 *    accepted ONLY if it picks exactly the same textures and descriptors as the known good one (>= 20 references
 *    each), so the image stays the same; anything else restores the state and runs the full 1.7 GB scan as before. */
/* (RC21 adianta_auto, tune, default 1) adaptive early release. The ceiling is the adianta value (menu "Frame pacing" Steady = 4; tune
 * adianta N); with adianta_auto 0 the ceiling is always used (fixed, as before). Live RC20 data (30 s windows, anti-lag 5 ms):
 *   game busy (mean wait < ~16 ms): adianta 4 = 0-15 stumbles, adianta 0 = 11-52 -> keep the ceiling;
 *   wait 17-19 ms: both ~0-6; game light (map / empty scene, mean wait 22-25 ms): adianta 4 = 34-163 stumbles (the frame sticks to the
 *   flip edge, jogo_ms 34.0/32.8, flips 3/1), adianta 0 = 0.
 *   wait 19.7-20.6 ms with adianta 4: 5-21 stumbles (the light side already); adianta 0 below 16 ms: 30-48.
 * So: release normally (0) after 3 seconds in a row with mean wait >= 20 ms; back to the ceiling as soon as one second has a mean
 * wait < 18 ms (2 ms hysteresis) or >= 2 stumbles (4 frames off 2 flips), then stay there at least 10 s (30 s after stumbles).
 * Seconds with fewer than 10 samples (frame gen off, menu) keep the state. Every 30 s one log line with the time in each mode. */
static float g_ad_eff = -1.0f; static int g_ad_rst; static const char *g_ad_tag = "";   /* (RC21e) g_ad_rst: engine changed, start tight; tag: " [Lossless]" in the log */
static float ad_tick(FILE *f, int t) {
  static int last_t = -1, loose, hi, hold, sw; static uint32_t tm[2]; static int t30 = -1;
  float A = g_adianta;
  if (t == last_t) return g_ad_eff >= 0 ? g_ad_eff : A;
  last_t = t;
  uint32_t n = g_ad_n, bad = g_ad_bad; double m = n ? g_ad_ws / n : 0; g_ad_ws = 0; g_ad_n = g_ad_bad = 0;
  if (g_ad_rst) { g_ad_rst = 0; loose = hi = 0; hold = 10; n = bad = 0; tm[0] = tm[1] = 0; sw = 0; t30 = t; }   /* (RC21e) */
  if (tune_num("adianta_auto", 1.0f) < 0.5f || A <= 0) { loose = hi = hold = 0; g_ad_eff = A; return A; }
  if (n >= 10) {
    if (!loose) { hi = m >= 20.0 ? hi + 1 : 0;
      if (hi >= 3 && hold <= 0) { loose = 1; hi = 0; sw++; fprintf(f, "t=%d adianta auto%s: jogo folgado (espera %.1f ms) -> solta normal (0)\n", t, g_ad_tag, m); } }
    else if (m < 18.0 || bad >= 4) { loose = 0; hold = bad >= 4 ? 30 : 10; sw++;
      fprintf(f, "t=%d adianta auto%s: jogo apertado (espera %.1f ms, %u fora de 2 trocas) -> solta %.0f ms antes\n", t, g_ad_tag, m, bad, A); }
    tm[loose]++; }
  if (hold > 0) hold--;
  if (t30 < 0) t30 = t;
  if (t - t30 >= 30) { if (tm[0] + tm[1]) fprintf(f, "t=%d adianta auto%s: %u s em %.0f ms (apertado), %u s em 0 (folgado), %d troca(s)\n", t, g_ad_tag, tm[0], A, tm[1], sw);
    tm[0] = tm[1] = 0; sw = 0; t30 = t; }
  g_ad_eff = loose ? 0.0f : A; return g_ad_eff;
}
static float tune_num(const char *key, float def) {
  /* (RC24) the file is read at most every 250 ms (about 100 places ask for a key), and at once after a change made here */
  static struct { char k[32]; float v; } c[256]; static int n, wr = -1; static uint64_t t0; uint64_t now = mono_ms();
  if (wr != g_tune_wr || now - t0 >= 250) { wr = g_tune_wr; t0 = now; n = 0; FILE *tf = fopen("/data/lpz/tune.txt", "r");
    if (tf) { while (n < 256 && fscanf(tf, "%31s %f", c[n].k, &c[n].v) == 2) n++; fclose(tf); } }
  float v = def; for (int i = 0; i < n; i++) if (!strcmp(c[i].k, key)) v = c[i].v;
  return v;
}
static void rapido_tick(FILE *f, int t) {
  int r = tune_num("rapido", 1.0f) >= 0.5f; static int prev = -1;
  if (r != prev) { fprintf(f, "t=%d carregamento rapido: %s\n", t, r ? "LIGADO (busca curta, lista leve direto, referencia salva)" : "desligado (como antes)"); prev = r; }
  g_rapido = r;
}
static const int XR_E[4] = {0, 1, 2, 6};
static struct { int ok, loaded; uint64_t a[4]; uint32_t d[4][8]; int ns; uint64_t sp[64][4]; } g_xr;   /* sp: lo, hi, region lo, region hi */
static struct { uint64_t addr[NEXT]; uint32_t w[NEXT], h[NEXT], sw[NEXT], desc[NEXT][8], fmt[NEXT], n[NEXT], cnt[2]; } g_xsnap;
static void xs_save(void) { memcpy(g_xsnap.addr, g_ext_addr, sizeof g_ext_addr); memcpy(g_xsnap.w, g_ext_w, sizeof g_ext_w); memcpy(g_xsnap.h, g_ext_h, sizeof g_ext_h); memcpy(g_xsnap.sw, g_ext_sw, sizeof g_ext_sw);
  memcpy(g_xsnap.desc, g_ext_desc, sizeof g_ext_desc); memcpy(g_xsnap.fmt, g_ext_fmt, sizeof g_ext_fmt); memcpy(g_xsnap.n, g_ext_n, sizeof g_ext_n); memcpy(g_xsnap.cnt, g_ext_cnt, sizeof g_ext_cnt); }
static void xs_load(void) { memcpy(g_ext_addr, g_xsnap.addr, sizeof g_ext_addr); memcpy(g_ext_w, g_xsnap.w, sizeof g_ext_w); memcpy(g_ext_h, g_xsnap.h, sizeof g_ext_h); memcpy(g_ext_sw, g_xsnap.sw, sizeof g_ext_sw);
  memcpy(g_ext_desc, g_xsnap.desc, sizeof g_ext_desc); memcpy(g_ext_fmt, g_xsnap.fmt, sizeof g_ext_fmt); memcpy(g_ext_n, g_xsnap.n, sizeof g_ext_n); memcpy(g_ext_cnt, g_xsnap.cnt, sizeof g_ext_cnt); }
static void xr_path(char *b, size_t n) { snprintf(b, n, "/data/lpz/xrs_busca_%d_%d.txt", g_hdr ? 1 : 0, RES_VAL[g_res_boot]); }   /* (RC23) the resolution the game started with, not the one picked in the menu for the next start */
static void xr_load(FILE *f) {
  if (g_xr.loaded) return; g_xr.loaded = 1;
  char pth[64]; xr_path(pth, sizeof pth); FILE *q = fopen(pth, "r"); if (!q) { fprintf(f, "busca rapida: sem resultado salvo (%s): primeira busca completa\n", pth); return; }
  int ok = fscanf(q, "LPZB1 %lx %lx %lx %lx", &g_xr.a[0], &g_xr.a[1], &g_xr.a[2], &g_xr.a[3]) == 4;
  for (int i = 0; ok && i < 4; i++) for (int j = 0; ok && j < 8; j++) ok = fscanf(q, "%x", &g_xr.d[i][j]) == 1;
  g_xr.ns = 0; while (ok && g_xr.ns < 64 && fscanf(q, "%lx %lx %lx %lx", &g_xr.sp[g_xr.ns][0], &g_xr.sp[g_xr.ns][1], &g_xr.sp[g_xr.ns][2], &g_xr.sp[g_xr.ns][3]) == 4) g_xr.ns++;
  fclose(q);
  g_xr.ok = ok && g_xr.a[0] && g_xr.a[1] && g_xr.ns > 0;
  fprintf(f, "busca rapida: resultado salvo %s (vetores %#lx, profundidade %#lx, %d faixas)\n", g_xr.ok ? "carregado" : "invalido", g_xr.a[0], g_xr.a[1], g_xr.ns);
}
static int xr_match(void) {
  for (int i = 0; i < 4; i++) { int e = XR_E[i]; if (g_ext_addr[e] != g_xr.a[i]) return 0; if (g_xr.a[i] && memcmp(g_ext_desc[e], g_xr.d[i], 32)) return 0; }
  return g_ext_cnt[0] >= 20 && g_ext_cnt[1] >= 20;
}
/* a good full result becomes the reference: chunks of the chosen textures merged into ranges, written to disk if new */
static void xr_learn(FILE *f) {
  if (!g_ext_addr[0] || !g_ext_addr[1] || !ext_ready()) return;
  static uint64_t ck[XH_MAX][3]; int nk = 0;
  for (int h = 0; h < g_xh_n; h++) { int ch = 0; for (int i = 0; i < 4; i++) if (g_ext_addr[XR_E[i]] && g_xh_base[h] == g_ext_addr[XR_E[i]]) ch = 1;
    if (!ch) continue; int d = 0; for (int q = 0; q < nk; q++) if (ck[q][0] == g_xh_ca[h]) d = 1; if (!d) { ck[nk][0] = g_xh_ca[h]; ck[nk][1] = g_xh_rs[h]; ck[nk][2] = g_xh_re[h]; nk++; } }
  if (!nk) return;
  for (int a = 1; a < nk; a++) for (int b = a; b > 0 && ck[b][0] < ck[b - 1][0]; b--) { uint64_t t3[3]; memcpy(t3, ck[b], 24); memcpy(ck[b], ck[b - 1], 24); memcpy(ck[b - 1], t3, 24); }
  uint64_t gap = 4ULL << 20; int ns;
  for (;;) { ns = 0;
    for (int q = 0; q < nk; q++) {
      if (ns && ck[q][1] == g_xr.sp[ns - 1][2] && ck[q][0] <= g_xr.sp[ns - 1][1] + gap) { if (ck[q][0] + (1 << 20) > g_xr.sp[ns - 1][1]) g_xr.sp[ns - 1][1] = ck[q][0] + (1 << 20); continue; }
      if (ns == 64) { ns = 65; break; }
      g_xr.sp[ns][0] = ck[q][0]; g_xr.sp[ns][1] = ck[q][0] + (1 << 20); g_xr.sp[ns][2] = ck[q][1]; g_xr.sp[ns][3] = ck[q][2]; ns++; }
    if (ns <= 64) break; gap *= 4; }
  int same = g_xr.ok; for (int i = 0; i < 4; i++) { int e = XR_E[i]; if (g_xr.a[i] != g_ext_addr[e] || (g_ext_addr[e] && memcmp(g_xr.d[i], g_ext_desc[e], 32))) same = 0; }
  for (int i = 0; i < 4; i++) { int e = XR_E[i]; g_xr.a[i] = g_ext_addr[e]; memcpy(g_xr.d[i], g_ext_desc[e], 32); }
  int old_ns = g_xr.ns; g_xr.ns = ns; g_xr.ok = 1;
  uint64_t tot = 0; for (int q = 0; q < ns; q++) tot += g_xr.sp[q][1] - g_xr.sp[q][0];
  fprintf(f, "busca rapida: referencia %s: %d faixas com os descritores (%.1f MiB), primeira %#lx..%#lx\n", same ? "confirmada" : "nova", ns, tot / 1048576.0, g_xr.sp[0][0], g_xr.sp[0][1]);
  if (same && old_ns == ns) return;
  char pth[64]; xr_path(pth, sizeof pth); FILE *q = fopen(pth, "w"); if (!q) return;
  fprintf(q, "LPZB1 %lx %lx %lx %lx\n", g_xr.a[0], g_xr.a[1], g_xr.a[2], g_xr.a[3]);
  for (int i = 0; i < 4; i++) { for (int j = 0; j < 8; j++) fprintf(q, " %08x", g_xr.d[i][j]); fprintf(q, "\n"); }
  for (int k = 0; k < ns; k++) fprintf(q, "%lx %lx %lx %lx\n", g_xr.sp[k][0], g_xr.sp[k][1], g_xr.sp[k][2], g_xr.sp[k][3]);
  fclose(q);
}
/* short search, levels 1 (ranges +-32 MiB) and 2 (their whole regions): 1 = accepted (same textures), -1 = not (state restored) */
static int ext_scan_quick(pid_t pid, FILE *f, int maxlv) {
  if (!g_rapido) return -1;
  xr_load(f); if (!g_xr.ok) return -1;
  static uint64_t t_log; int lg = mono_ms() - t_log >= 10000;
  for (int lv = 1; lv <= maxlv; lv++) {
    static uint64_t rg[64][2]; uint64_t tot = 0;
    for (int k = 0; k < g_xr.ns; k++) {
      uint64_t lo = lv == 1 ? (g_xr.sp[k][0] > g_xr.sp[k][2] + (32ULL << 20) ? g_xr.sp[k][0] - (32ULL << 20) : g_xr.sp[k][2]) : g_xr.sp[k][2];
      uint64_t hi = lv == 1 ? (g_xr.sp[k][1] + (32ULL << 20) < g_xr.sp[k][3] ? g_xr.sp[k][1] + (32ULL << 20) : g_xr.sp[k][3]) : g_xr.sp[k][3];
      rg[k][0] = lo; rg[k][1] = hi; tot += hi - lo; }
    if (tot > g_full_bytes / 10 * 6) { if (lg) fprintf(f, "busca rapida: nivel %d pularia pouco (%.0f MiB de %.0f): pulado\n", lv, tot / 1048576.0, g_full_bytes / 1048576.0); continue; }
    xs_save();
    int r = ext_scan_core(pid, f, (const uint64_t (*)[2])rg, g_xr.ns);
    if (r && xr_match() && ext_ready()) {   /* the reference was ready (xr_learn): the short one must be too, or the full scan decides */ fprintf(f, "busca rapida: nivel %d ACEITA (as mesmas texturas: vetores %#lx %u refs, profundidade %#lx %u refs) em %u ms, %.0f MiB\n", lv, g_ext_addr[0], g_ext_cnt[0], g_ext_addr[1], g_ext_cnt[1], g_scan_ms, g_scan_bytes / 1048576.0); return 1; }
    if (lg) { t_log = mono_ms(); fprintf(f, "busca rapida: nivel %d nao confirmou (vetores %#lx %u refs, profundidade %#lx %u refs; esperado %#lx / %#lx) em %u ms\n", lv, g_ext_addr[0], g_ext_cnt[0], g_ext_addr[1], g_ext_cnt[1], g_xr.a[0], g_xr.a[1], g_scan_ms); }
    xs_load();
  }
  return -1;
}
#ifdef LPZ_TEST_CODE
/* (RC12) READ-ONLY scan for a player mask (stencil / ID / 8-bit targets) and the game's screen-space shadow mask. Off by default
 * (tune stencil_cap 1): then every 20 s, at most 6 times per session, the game's memory is walked (the same regions as ext_scan) for
 * texture descriptors (T#) of scene size (50..67% of 4K: 1900..2600 x 1060..1460) and half scene size (950..1300 x 530..730) in
 * the small formats (8/16 bits, 1-2 channels: GFX10 formats 1..19) plus any 32-bit format that is not the known depth/vectors.
 * Each one is logged (address, format, size, swizzle, how many descriptors point at it) and the 12 most referenced 8/16-bit ones
 * are copied raw (tiled, as in memory) to /data/lpz/stencil/sN_<addr>_f<fmt>_<w>x<h>_sw<sw>.bin together with the game's vectors
 * and depth (raw) and the HUD-less scene colour candidates. Nothing is written to the game; with the key at 0 nothing runs. */
static int st_bpp(uint32_t fmt) { return fmt <= 6 ? 1 : fmt <= 19 ? 2 : fmt < 71 ? 4 : 8; }
static void st_dump1(pid_t pid, FILE *f, int k, const char *tag, uint64_t a, uint32_t fmt, uint32_t w, uint32_t h, uint32_t sw) {
  if (!a || !w || !h) return;
  uint64_t len = (uint64_t)((w + 255) & ~255u) * ((h + 255) & ~255u) * st_bpp(fmt); if (len > (48ULL << 20)) len = 48ULL << 20;
  if (vm_covers(pid, a, len) != 1) { fprintf(f, "estencil: %s %#lx fora da memoria mapeada, nao copiado\n", tag, (unsigned long)a); return; }
  char nm[160]; snprintf(nm, sizeof nm, "/data/lpz/stencil/s%d_%s_%lx_f%u_%ux%u_sw%u.bin", k, tag, (unsigned long)a, fmt, w, h, sw);
  FILE *o = fopen(nm, "wb"); if (!o) return;
  static uint8_t buf[1 << 20]; uint64_t done = 0;
  for (uint64_t off = 0; off < len; off += sizeof buf) { uint32_t n = len - off < sizeof buf ? (uint32_t)(len - off) : (uint32_t)sizeof buf;
    if (kernel_proc_copyout(pid, a + off, buf, n)) break; fwrite(buf, 1, n, o); done += n; usleep(500); }
  fclose(o); fprintf(f, "estencil: copia %s (%lu bytes)\n", nm, (unsigned long)done);
}
static void st_tick(pid_t pid, FILE *f, int t) {
  static int nd, tl = -100000;
  { static int mj = -1, sj = -1; int m = (int)(tune_num("mascara_jogo", 0.0f) + 0.5f), sm = tune_num("sombra_jogo", 0.0f) >= 0.5f;   /* (RC12) reserved keys */
    if (m != mj || sm != sj) { if (m || sm) fprintf(f, "t=%d mascara_jogo=%d sombra_jogo=%d: ainda sem efeito (precisa dos dumps de stencil_cap 1 para saber a textura e o bit)\n", t, m, sm); mj = m; sj = sm; } }
  if (nd >= 6 || tune_num("stencil_cap", 0.0f) < 0.5f || t - tl < 20) return;
  tl = t; nd++;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid}; size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0)) return;
  sz = sz * 4 / 3; char *map = malloc(sz); uint8_t *buf = malloc(1 << 20);
  if (!map || !buf || sysctl(mib, 4, map, &sz, NULL, 0)) { free(map); free(buf); return; }
  static struct { uint64_t base; uint32_t fmt, sw, w, h, n, d[8]; } y[512]; int ny = 0; uint64_t total = 0, ms0 = mono_ms();
  for (char *p = map; p < map + sz;) {
    struct kinfo_vmentry *e = (struct kinfo_vmentry *)p; if (e->kve_structsize <= 0) break; p += e->kve_structsize;
    uint64_t len = e->kve_end - e->kve_start;
    if (!(e->kve_protection & 1) || len > (2ULL << 30) || e->kve_start < 0x1000000000ULL || e->kve_start >= 0x1100000000ULL) continue;
    for (uint64_t off = 0; off < len; off += 1 << 20) {
      uint32_t n = len - off < (1u << 20) ? (uint32_t)(len - off) : (1u << 20);
      if (kernel_proc_copyout(pid, e->kve_start + off, buf, n)) break;
      total += n; const uint32_t *wv = (const uint32_t *)buf;
      for (uint32_t i = 0; i + 8 <= n / 4; i++) {
        uint32_t w1 = wv[i + 1], w2 = wv[i + 2], w3 = wv[i + 3]; if ((w3 >> 28) != 9) continue;
        uint32_t fmt = (w1 >> 20) & 0x1ff, sw = (w3 >> 20) & 0x1f;
        if (fmt == 0 || fmt == 22 || fmt == 29 || fmt == 56 || fmt == 71) continue;   /* depth, vectors, colour: known */
        uint32_t w = ((w2 & 0x3fff) << 2 | w1 >> 30) + 1, h = ((w2 >> 14) & 0x3fff) + 1;
        int full = w >= 1900 && w <= 2600 && h >= 1060 && h <= 1460, half = w >= 950 && w <= 1300 && h >= 530 && h <= 730;
        if (!full && !half) continue;
        { uint32_t w6 = wv[i + 6]; if (w6 & 0xff00ffffu) continue; }
        uint64_t base = ((uint64_t)wv[i] << 8) | ((uint64_t)(w1 & 0xff) << 40); int j;
        for (j = 0; j < ny; j++) if (y[j].base == base && y[j].fmt == fmt) { y[j].n++; break; }
        if (j == ny && ny < 512) { y[ny].base = base; y[ny].fmt = fmt; y[ny].sw = sw; y[ny].w = w; y[ny].h = h; y[ny].n = 1; for (int q = 0; q < 8; q++) y[ny].d[q] = wv[i + q]; ny++; }
      }
    }
    if (mono_ms() - ms0 > 60000) break;
  }
  free(map); free(buf);
  fprintf(f, "t=%d estencil %d/6: %.0f MiB lidos em %lu ms, %d texturas pequenas no tamanho da cena (ou metade)\n", t, nd, total / 1048576.0, (unsigned long)(mono_ms() - ms0), ny);
  for (int j = 0; j < ny; j++) if (y[j].n >= 2) fprintf(f, "  est base=%#lx fmt=%u (%d B/px) %ux%u sw=%u vezes=%u T#=%08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned long)y[j].base, y[j].fmt, st_bpp(y[j].fmt), y[j].w, y[j].h, y[j].sw, y[j].n,
                                         y[j].d[0], y[j].d[1], y[j].d[2], y[j].d[3], y[j].d[4], y[j].d[5], y[j].d[6], y[j].d[7]);   /* the full descriptor: the next build can bind it as is */
  mkdir("/data/lpz/stencil", 0777);
  for (int k = 0; k < 12; k++) { int b = -1;   /* the 12 most referenced 8/16-bit ones (and 32-bit single-channel-ish formats after) */
    for (int j = 0; j < ny; j++) if (y[j].n >= 2 && (b < 0 || (st_bpp(y[j].fmt) <= 2) > (st_bpp(y[b].fmt) <= 2) || ((st_bpp(y[j].fmt) <= 2) == (st_bpp(y[b].fmt) <= 2) && y[j].n > y[b].n))) b = j;
    if (b < 0) break;
    char tg[16]; snprintf(tg, sizeof tg, "c%d", k); st_dump1(pid, f, nd, tg, y[b].base, y[b].fmt, y[b].w, y[b].h, y[b].sw); y[b].n = 0; }
  st_dump1(pid, f, nd, "vetores", g_ext_addr[0], 29, g_ext_w[0], g_ext_h[0], g_ext_sw[0]);
  st_dump1(pid, f, nd, "prof", g_ext_addr[1], 22, g_ext_w[1], g_ext_h[1], g_ext_sw[1]);
  for (int e = 3; e < 6; e++) { char tg[16]; snprintf(tg, sizeof tg, "cor%d", e); st_dump1(pid, f, nd, tg, g_ext_addr[e], g_ext_fmt[e] ? g_ext_fmt[e] : 56, g_ext_w[e], g_ext_h[e], g_ext_sw[e]); }
}
#endif   /* (RC18) stencil_cap: test builds only */
static int ext_scan(pid_t pid, FILE *f) {
  if (ext_scan_quick(pid, f, 2) == 1) return 1;
  int r = ext_scan_core(pid, f, NULL, 0);
  if (r && g_rapido) xr_learn(f);
  return r;
}
/* Rebuilds the descriptor tables and the lists (after the game textures are found). */
/* XRS Sync: the 2 mid lists in the double area; only enabled in the game with tune sync != 0. */
static void lp_mid_setup(pid_t pid, FILE *f, struct mh_state *s) {
  s->dbl_words[0] = s->dbl_words[1] = 0; g_mid_words[0] = g_mid_words[1] = 0;
  if (MH_OFF_DBL < g_lp->off_ui + 4096 + FONT_LEN + 0x2000 || MH_OFF_DBL + 2 * MH_DBL_SLOT > g_lp->off_images) { fprintf(f, "xrs sync: sem espaco\n"); return; }
  uint8_t *st = calloc(1, 2 * MH_DBL_SLOT); if (!st) return;
  uint32_t wd[2]; for (int k = 0; k < 2; k++) wd[k] = lp_build_mid((uint32_t *)(st + k * MH_DBL_SLOT), k);
  int ok = wd[0] && wd[1] && upload(pid, g_va + MH_OFF_DBL, st, 2 * MH_DBL_SLOT, f, "xrs sync") == 0;
  { /* (RC10) one-line signature of the running state: the combo turned on live must equal the one built at the opening */
    uint32_t hm = 2166136261u, hp = 2166136261u; const uint8_t *q = st;
    for (uint32_t i = 0; i < wd[0] * 4 && i < MH_DBL_SLOT; i++) hm = (hm ^ q[i]) * 16777619u;
    for (uint32_t p = 0; p < g_lp->npasses; p++) { const struct lp_pass *pp = &g_lp->passes[p]; uint32_t v[3] = {pp->k, pp->mode, pp->nbind};
      for (int j = 0; j < 3; j++) hp = (hp ^ v[j]) * 16777619u; for (int j = 0; j < pp->nbind; j++) hp = (hp ^ (uint32_t)(uint16_t)pp->ref[j]) * 16777619u; }
    fprintf(f, "assinatura: pipe=%s passes=%u meio=%u palavras lista=%08x passes=%08x leve=%d lite=%d leve2=%#x combo=%d (abertura=%d)\n",
            g_lp == &EXL ? "XRS+Lossless" : g_lp == &EXB ? "XRS" : "outro", g_lp->npasses, wd[0], hm, hp, g_mid_skip, g_lite_on, (unsigned)g_leve2, g_combo_act, g_combo_boot); }
  free(st);
  if (lsl_sync()) fprintf(f, "lsl_portao %d: %s\n", g_lsl_pt, g_lsl_pt == 2 ? "portao fora = meio pulado (pacote de condicao da RC24b)" : g_lsl_pt ? "portao fora = os passes que escrevem o quadro saem na entrada (sem pacote de condicao)" : "RC24 (meio sempre roda)");
  if (lsl_sync() && g_lsl_pt == 2) fprintf(f, "lsl_portao: %d passes pulados no fora, %d do historico rodam sempre, quadro real de reserva no passe %d\n", g_sy_nskip, g_sy_nhist, g_sy_fb);
  fprintf(f, "xrs sync: listas do meio %u %u palavras ok=%d\n", wd[0], wd[1], ok);
  if (!ok) return;
  g_mid_words[0] = wd[0]; g_mid_words[1] = wd[1]; s->off_dbl = MH_OFF_DBL;
  for (int k = 0; k < 2; k++) { s->dbl_ov[k][0] = g_mid_ov[k]; s->dbl_ov[k][1] = s->dbl_ov[k][2] = s->dbl_ov[k][3] = 0; }   /* correct FPS in the default counter of the mid list */
  if (g_sync_md > 0) { s->dbl_words[0] = wd[0]; s->dbl_words[1] = wd[1]; }
}
/* GPU clock at the start of the generated frame's list (word 400 of the menu buffer), read 100x/s: finds the flip grid. */
static uint32_t g_sync_ts[256]; static int g_sync_n; static uint32_t g_sync_last;
/* (RC24b) proof on the console: one look per finished mid list. The mark (word 456) is written only inside the condition: new on a
 * pair that ran, old on a skip. g_lp_c: ran ok, skipped ok, skipped but wrote, ran without writing. */
static uint32_t g_lp_c[4];
static void lsl_check(pid_t pid) {
  static uint32_t last; uint32_t u[LSL_MARK + 1 - 402];
  if (!lsl_sync() || g_lsl_pt != 2 || !g_mid_words[0] || kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, u, sizeof u)) return;
  uint32_t t0 = u[0], en = u[412 - 402]; if (!t0 || t0 == last || (int32_t)(en - t0) <= 0) return;   /* the list is still running */
  last = t0; int ran = (int32_t)(u[LSL_MARK - 402] - t0) > 0; g_lp_c[u[408 - 402] ? (ran ? 0 : 3) : (ran ? 2 : 1)]++;
}
static void sync_sample(pid_t pid) {
  if (!g_sync_pipe || !g_lp) return;
  lsl_check(pid);
  uint32_t v = 0; if (kernel_proc_copyout(pid, g_va + g_lp->off_ui + 400 * 4, &v, 4) || !v || v == g_sync_last) return;
  g_sync_last = v; g_sync_ts[g_sync_n++ & 255] = v;
}
/* (RC23, tune volta_menu, live, default 1; 0 = RC22) the LPZ menu paused the game: the paused frame has fewer references to the vectors
 * than the chosen one, so no copy ran and the copy area still holds the vectors from before the pause. From the moment the menu closes
 * until two new copies were made (at most 4 s) the gate gets mode 0: the mid is the real frame repeated, as in any skip, and nothing
 * reads the vectors. If the copy never stopped (menu without pause) nothing happens. vcopy_tick keeps the clean reference meanwhile. */
static uint64_t g_vc_dst; static int g_vc_fase, g_volta = 1, g_vs, g_vs_pm, g_vs_log; static uint64_t g_vs_t0, g_vs_cp0;
static void volta_fast(pid_t pid) {
  if (g_menu_open || g_big) { g_vs_pm = 1; if (!g_vs) return; }
  else if (g_vs_pm) { g_vs_pm = 0; g_vs_t0 = mono_ms(); g_vs_cp0 = ~0ULL; }
  int was = g_vs, on = 0;
  if (g_vs_t0 && !g_vs_pm && g_volta && g_sync_pipe && g_lp == &EXB && g_sync_md > 0 && g_vc_fase == 2 && g_vc_dst && g_sub_stg && mono_ms() - g_vs_t0 < 4000) {
    uint64_t cp = 0, calls = 0;
    if (!kernel_proc_copyout(pid, g_sub_stg + MH_SUB_DATA + __builtin_offsetof(struct sub_area, cp_frame), &cp, 8)
        && !kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, calls), &calls, 8)) {
      int stale = calls > cp + 2;
      if (g_vs_cp0 == ~0ULL) { g_vs_cp0 = cp; on = stale; }
      else on = stale || cp < g_vs_cp0 + 2; } }
  if (!on) g_vs_t0 = 0;
  if (on != was && g_sync_pipe && g_lp == &EXB) { uint32_t md = on ? 0 : (uint32_t)g_sync_md; g_vs = on; g_vs_log = 1; kernel_proc_copyin(pid, &md, g_va + g_lp->off_ui + 407 * 4, 4); }
  else g_vs = on;
}
/* (RC19 carga_auto) Adaptive load: the RC18 menu row and config existed but nothing drove g_cg_hold/dir/t0 (no carga_tick in RC18).
 * Once a second with XRS Sync on the XRS pipe: GPU-heavy = skips with the game on time (min slack of the second > -3 ms, same rule
 * as res_auto). Pause: 3+ such skips in 2 seconds running or 6+ in one second -> fade out 0.5 s (EXT 35 = 1, EXT 34 = GPU clock of
 * the mid list, lpz_cg in lwa2/mbl2), then Car shadows B and XRS Smoothing paused (g_cg_hold: EXT 113/96 written 0). Back: after
 * "hmin" s paused (10, doubled when it pauses again within 30 s of coming back, up to 120) with 5 s of no GPU skip -> effects back
 * with a 0.5 s fade in. Off (menu Adaptive load Off, or another engine): hold/dir/t0 = 0 at once = the path as before. */
static void cg_ext(pid_t pid) { uint32_t cg[2] = {g_cg_t0, g_cg_dir};
  for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) kernel_proc_copyin(pid, cg, lp_img_addr((int)i) + 34 * 4, 8); }
static int g_mp_force;   /* (RC20) carga_tick: print the per-pass mid cost at the pause (before) and 5 s into it (during) */
static void carga_tick(pid_t pid, FILE *f, int t, unsigned pul, double fol) {
  static int st = 0, t_st = 0, run = 0, calm = 0, hmin = 10, t_back = -1000;   /* st: 0 normal, 1 fading out, 2 paused, 3 fading in */
  int on = 0 && g_carga && g_lp == &EXB && g_sync_md > 0;   /* (RC21c) Adaptive load out of the menu: never on (the code stays) */
  if (!on) { if (st || g_cg_hold || g_cg_dir) { st = 0; g_cg_hold = 0; g_cg_dir = 0; g_cg_t0 = 0; cg_ext(pid); s2_write(pid, f, t, 0); fprintf(f, "t=%d carga adaptativa: desligada, efeitos de volta\n", t); } run = calm = 0; return; }
  /* (RC21) GPU skips = the gate's count of skips whose mid list started on time (UI word 419: raw slack >= 0); skips with the game
   * late (slack < 0) are CPU and no longer pause (RC20 city: pauses at -0.99/-1.60 ms slack, skips went on paused). A second with half
   * or more of the game frames late (> 34.5 ms) does not count either. */
  static uint32_t g419 = 0xffffffffu; static uint64_t cn0, cl0; uint32_t w419 = 0; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 419 * 4, &w419, 4);
  if (g_it_n[1] < cn0 || g_it_late[1] < cl0) cn0 = cl0 = 0;   /* trip_report zeroes them every 30 s */
  uint64_t dn = g_it_n[1] - cn0, dl = g_it_late[1] - cl0; cn0 = g_it_n[1]; cl0 = g_it_late[1];
  int gp = g419 == 0xffffffffu ? 0 : (int)(w419 - g419); g419 = w419; if (gp < 0 || gp > 1000) gp = 0; if (dn >= 10 && dl * 2 >= dn) gp = 0; (void)pul;
  uint32_t now = 0; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &now, 4);
  run = gp ? run + gp : 0; calm = gp ? 0 : calm + 1;
  if (st == 0 && (gp >= 6 || (gp && run >= 3 && run > gp))) {
    st = 1; t_st = t; g_cg_dir = 1; g_cg_t0 = now; cg_ext(pid); if (t - t_back < 30 && hmin < 120) hmin *= 2;
    g_mp_force = 1;
    fprintf(f, "t=%d carga adaptativa: PAUSA (pulos de GPU %d de %u, seguidos %d, folga %.2f ms): sombra B e suavizacao saem em 0,5 s, voltam apos %d s sem pulo\n", t, gp, pul, run, fol, hmin); return; }
  if (st == 1 && t - t_st >= 1) { st = 2; t_st = t; g_cg_hold = 1; s2_write(pid, f, t, 0); return; }
  if (st == 2 && t - t_st == 5) g_mp_force = 1;   /* (RC20) 5 s paused: the cost during the pause */
  if (st == 2 && t - t_st >= hmin && calm >= 5) { st = 3; t_st = t; g_cg_hold = 0; g_cg_dir = 2; g_cg_t0 = now; cg_ext(pid); s2_write(pid, f, t, 0); t_back = t;
    fprintf(f, "t=%d carga adaptativa: VOLTA (pausada %d s, 5 s sem pulo de GPU): efeitos voltam em 0,5 s\n", t, hmin); return; }
  if (st == 3 && t - t_st >= 1) { st = 0; g_cg_dir = 0; g_cg_t0 = 0; cg_ext(pid); }
  if (st == 0 && t - t_back > 300) hmin = 10;
}
static uint64_t g_et_prev = ~0ull, g_et_xrs;   /* (RC21e) early_ticks last written; the XRS value (0 until XRS ran) */
/* (RC21e) the adaptive early release in the Lossless + Guard engine. sync_tick (and ad_tick in it) only runs with the XRS Sync passes
 * (g_sync_pipe), so in Lossless the value stayed at whatever XRS left, or 0 when the session opened in Lossless. tune adianta_ls (live):
 * 1 (default) = the same ad_tick rule; 0 = as before (the value XRS left). An engine change starts the rule again (tight, 10 s). */
static void ls_pace_tick(pid_t pid, FILE *f, struct mh_state *s, int t) {
  static int in_ls, tl = -1; if (s->stage != 5 || t == tl) return; tl = t;
  int on = s->pipe_kind == 8u && g_lp == &LG50 && !g_sync_pipe && tune_num("adianta_ls", 1.0f) >= 0.5f;
  if (on != in_ls) { in_ls = on; if (on || g_sync_pipe) g_ad_rst = 1; g_ad_tag = on ? " [Lossless]" : "";
    if (!on && s->pipe_kind == 8u && g_tsc_mhz > 0) { uint64_t et = g_et_xrs; if (!kernel_proc_copyin(pid, &et, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, early_ticks), 8)) g_et_prev = et; } }
  if (on && g_tsc_mhz > 0) { float ad = ad_tick(f, t); uint64_t et = ad > 0 && ad < 12 ? (uint64_t)(ad * 1000.0 * g_tsc_mhz) : 0;
    if (et != g_et_prev && !kernel_proc_copyin(pid, &et, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, early_ticks), 8)) { fprintf(f, "t=%d constancia [Lossless]: solta o jogo ate %.1f ms antes da troca\n", t, et ? ad : 0.0f); g_et_prev = et; } }
  { static int t30 = -100; static uint32_t pk = ~0u, pa = ~0u; static uint64_t pe = ~0ull;   /* the values in the game's state now, per engine */
    if (t - t30 >= 30 || s->pipe_kind != pk || s->al_us != pa || (s->early_ticks != pe && t - t30 >= 5)) { t30 = t; pk = s->pipe_kind; pa = s->al_us; pe = s->early_ticks;
      fprintf(f, "t=%d ritmo em uso [%s]: solta %.1f ms antes (%s), anti-lag %u us, fila_max %d\n", t, pk == 10u ? "XRS" : pk == 8u ? "Lossless + Guard" : pk == 9u ? "MihawkGen + Guard" : "outro",
              g_tsc_mhz > 0 ? s->early_ticks / 1000.0 / g_tsc_mhz : 0.0, g_sync_pipe ? "regra do XRS" : on ? "adianta_ls 1" : pk == 8u ? "adianta_ls 0: valor deixado pelo XRS" : "sem regra neste motor", s->al_us, s->fila_max); } }
}
/* (RC21f) tune grade_fix (live, default 1; 0 = RC21e). The vsync grid A only moved when >= 20% of the stamps were locked. With almost
 * every game frame late (city, t=840-885 of the RC21e log) it stayed put, and the gate's 32-bit w400 - A is only right up to one turn
 * of the GPU clock (2^32 ticks = 43.0 s, not a multiple of T: each turn moved the phase by 5.94 ms). Without a lock A now moves on by
 * whole vsyncs, kept ~1 s behind the clock; the number of vsyncs comes from the host clock (no 32-bit turn in it, loading screens
 * included). The period of those steps is measured between locks (long run), so its error does not build up. Locked = nothing changes. */
static double sync_host_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
struct sync_grid { double ta, dsum, frac, tu; uint64_t ksum; uint32_t alock; int ok, adv; };   /* ta: host ms of A; dsum/ksum: period between locks; tu: unlocked since */
static double grid_period(const struct sync_grid *g, uint32_t T) { double p = g->ksum >= 1200 ? g->dsum / (double)g->ksum : (double)T; return fabs(p - (double)T) < 300.0 ? p : (double)T; }
static uint32_t grid_step(struct sync_grid *g, uint32_t A, uint32_t last, int locked, double now, uint32_t T) {   /* returns the A to use */
  if (locked) { double ta = now - (double)(int32_t)(last - A) / 99824.0;   /* last: the newest stamp, read now */
    if (g->ok && ta - g->ta > 0 && ta - g->ta < 30000.0) { double d = (double)(uint32_t)(A - g->alock); uint64_t k = (uint64_t)(d / (double)T + 0.5); if (!g->adv && k > 0 && fabs(d - (double)k * T) < 30.0 * (double)k + 6000.0) { g->dsum += d; g->ksum += k; } }
    g->ta = ta; g->alock = A; g->frac = 0; g->ok = 1; g->adv = 0; g->tu = 0; return A; }
  if (!g->ok) return A;
  if (g->tu == 0) g->tu = now;
  double P = grid_period(g, T), n = floor((now - g->ta) * 99824.0 / P) - 60.0; if (n < 1) return A;
  double st = n * P + g->frac, w = floor(st + 0.5); g->frac = st - w; g->ta += n * P / 99824.0; g->adv = 1;
  return A + (uint32_t)(uint64_t)w; }
/* (RC21f) tune corte_topo (live, default 0 = RC21e): the gate's margin follows the whole cost after the gate (max + 0.3 ms) instead of
 * stopping at 2.5 ms, so a mid that would still be writing the buffer at its vsync is skipped. Every late mid avoided this way is a
 * skipped one (the real frame repeats). More than 2% of skips in 10 s = back to 2.5 ms for 30 s. Never above 7 ms. */
static float corte_topo(pid_t pid, FILE *f, int t, float mx, float def) {
  static uint32_t p[2], l0; static int t0 = -1, t_off = -1000, st = -1; uint32_t c[2] = {0, 0}, l = 0; int on = tune_num("corte_topo", 0.0f) >= 0.5f;
  kernel_proc_copyout(pid, g_va + g_lp->off_ui + 409 * 4, c, 8); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 452 * 4, &l, 4);
  if (t0 < 0 || c[0] < p[0] || c[1] < p[1] || l < l0) { t0 = t; p[0] = c[0]; p[1] = c[1]; l0 = l; }
  if (t - t0 >= 10) { uint32_t r = c[0] - p[0], k = c[1] - p[1], lt = l - l0; t0 = t; p[0] = c[0]; p[1] = c[1]; l0 = l;
    if (r + k) fprintf(f, "t=%d corte_topo=%d: em 10 s, meios %u, tardios %u (%.1f%%), pulos %u (%.1f%%)\n", t, on, r, lt, r ? 100.0 * lt / r : 0.0, k, 100.0 * k / (r + k));
    if (on && k * 50 > r + k && t - t_off >= 30) { t_off = t; fprintf(f, "t=%d corte_topo: pulos acima de 2%%, margem volta a 2,5 ms por 30 s\n", t); } }
  int a = on && t - t_off >= 30; if (a != st) { st = a; fprintf(f, "t=%d corte_topo: %s\n", t, a ? "margem = custo depois do portao + 0,3 ms" : "margem com teto de 2,5 ms"); }
  if (!a) return def;
  float m = mx + 0.3f; return m < def ? def : m > 7.0f ? 7.0f : m; }
static void sync_tick(pid_t pid, FILE *f, struct mh_state *s, int t) {
  if (!g_sync_pipe || !g_lp || s->stage != 5) return;
  uint32_t want0 = g_sync_md > 0 ? g_mid_words[0] : 0, want1 = g_sync_md > 0 ? g_mid_words[1] : 0;
  { int live = want0 != 0 && g_set.fg; if (live != g_sync_live) { g_sync_live = live; ui_push(pid); fprintf(f, "t=%d desenho por cima: %s\n", t, live ? "antes do meio (Sync)" : "no real"); } }
  if (s->dbl_words[0] != want0 || s->dbl_words[1] != want1) {
    s->dbl_words[0] = want0; s->dbl_words[1] = want1; s->off_dbl = MH_OFF_DBL;
    kernel_proc_copyin(pid, &s->off_dbl, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, off_dbl), sizeof s->off_dbl);
    kernel_proc_copyin(pid, s->dbl_words, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, dbl_words), sizeof s->dbl_words);
    kernel_proc_copyin(pid, s->dbl_ov, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, dbl_ov), sizeof s->dbl_ov);
    fprintf(f, "t=%d xrs sync: modo %.0f (listas %u %u)\n", t, g_sync_md, want0, want1);
  }
  /* grid: T measured (1664486 ticks per flip); A = the group of stamps locked to vsync (~0.4 ms after it) */
  static uint32_t A = 0; const uint32_t T = 1664486u; int lock = 0;
  int n = g_sync_n < 256 ? g_sync_n : 256;
  if (n >= 20) {   /* lock the grid in ~1 s */
    int best = -1, bc = 0;
    /* phase with a SIGNED difference: unsigned (a - b) % T is wrong when b comes later (2^32 is not a multiple of T) */
#define SYNC_PH(x) ((uint32_t)((((int64_t)(int32_t)(x)) % (int64_t)T + (int64_t)T) % (int64_t)T))
#define SYNC_NEAR(x) (SYNC_PH(x) < 3000u || SYNC_PH(x) > T - 3000u)
    for (int i = 0; i < n; i++) { int c = 0; for (int j = 0; j < n; j++) if (SYNC_NEAR(g_sync_ts[j] - g_sync_ts[i])) c++; if (c > bc) { bc = c; best = i; } }
    static int nl_; lock = g_sync_n != nl_; nl_ = g_sync_n;   /* only with new stamps */
    if (best >= 0 && bc * 5 >= n) A = g_sync_ts[best]; else lock = 0;   /* >= 20% locked: new grid; otherwise keep the previous one (T is fixed) */
    if (bc * 5 >= n && A) { /* pull A to the most RECENT locked stamp of the same phase (32-bit differences) */
      for (int j = 0; j < n; j++) { uint32_t d = SYNC_PH(g_sync_ts[j] - A); if (SYNC_NEAR(g_sync_ts[j] - A) && (int32_t)(g_sync_ts[j] - A) > 0) A = g_sync_ts[j] - (d < 3000u ? d : d - T); } }
  }
  { static struct sync_grid gr; static int t_un = -1, t_lg = 0, pg = -1; int gf = tune_num("grade_fix", 1.0f) >= 0.5f; double hm = sync_host_ms();
    if (gf != pg) { fprintf(f, "t=%d grade_fix=%d (%s)\n", t, gf, gf ? "sem trava a grade do vsync anda sozinha" : "sem trava a grade fica parada, como a RC21e"); pg = gf; if (!gf) memset(&gr, 0, sizeof gr); }
    if (A && gf) A = grid_step(&gr, A, g_sync_last, lock, hm, T);
    if (A && !lock && t_un < 0) { t_un = t; t_lg = t; }
    else if (!lock && t_un >= 0 && t - t_lg >= 10) { t_lg = t; fprintf(f, "t=%d xrs sync: grade sem trava ha %d s (%s), periodo %.2f ticks, A=%u\n", t, t - t_un, gf ? "andando por vsyncs inteiros" : "parada", grid_period(&gr, T), A); }
    else if (lock && t_un >= 0) { if (t - t_un >= 3) fprintf(f, "t=%d xrs sync: grade travou de novo depois de %d s sem trava\n", t, t - t_un); t_un = -1; } }
  /* (RC21d, measure only) every mid that ran, counted by the gate itself on the GPU (UI 451 mids, 452 list ended after the vsync that
   * shows its buffer, 453 largest delay in ticks; the RC21b log saw ~17 of ~300 mids). Log every 10 s. */
  if (g_sync_md > 0) { static int tv = -100; static uint32_t pv[2]; static int pvok;
    if (t - tv >= 10) { uint32_t c[3] = {0, 0, 0}, z = 0; tv = t;
      if (!kernel_proc_copyout(pid, g_va + g_lp->off_ui + 451 * 4, c, 12)) { kernel_proc_copyin(pid, &z, g_va + g_lp->off_ui + 453 * 4, 4);
        if (c[0] < pv[0] || c[1] < pv[1]) pv[0] = pv[1] = 0;   /* new lists: the words start at 0 */
        uint32_t nm = c[0] - pv[0], nl = c[1] - pv[1]; pv[0] = c[0]; pv[1] = c[1];
        if (lsl_sync() && g_lsl_pt == 2) fprintf(f, "t=%d lsl_portao: rodou %u, pulado %u, ERRO pulado mas gravou %u, ERRO rodou sem gravar %u\n", t, g_lp_c[0], g_lp_c[1], g_lp_c[2], g_lp_c[3]);
        if (pvok && nm) fprintf(f, "t=%d xrs sync: %u de %u meios terminaram depois do vsync (%.1f%%), maior atraso %.2f ms\n", t, nl, nm, 100.0 * nl / nm, c[2] / 99824.0);
        pvok = 1; } } }
  float bud_ms = g_sync_bud + 0.5f;   /* RC17: syncbud + 0.5 ms */
  { /* (RC19) tune syncbud_auto (live, default 1; 0 = RC17 fixed): the gate's margin from the cost of the passes AFTER the gate only
     * (UI 420 = clock right after the gate, 412 = end of the mid list; only frames that ran, UI 408 = 1): max of the last 8 samples
     * + 0.7 ms, between 1.0 and 2.5 ms (RC18 used 402..412, the whole list).
     * Flip: the generated frame's flip was queued in an EARLIER list; the mid list rewrites that queued buffer in place and nothing
     * makes the flip wait for it. Passes still running at that vsync = the scan-out reads the buffer while the last passes write
     * it (top rows of the old content). The gate is the only guard, so the max (not a mean) + 0.7 and the log of both values. */
    static float cs[8], gs; static int ci, cn; static uint32_t l402; static float bprev = -1; static int tlog = -100;
    if (tune_num("syncbud_auto", 1.0f) >= 0.5f && g_sync_md > 0) {
      for (int k = 0; k < 4; k++) { uint32_t a0 = 0, ok = 0, e = 0, a1 = 1, g = 0;
        kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &a0, 4); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 408 * 4, &ok, 4);
        kernel_proc_copyout(pid, g_va + g_lp->off_ui + 420 * 4, &g, 4);
        kernel_proc_copyout(pid, g_va + g_lp->off_ui + 412 * 4, &e, 4); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &a1, 4);
        float c = (float)((int32_t)(e - g) / 99824.0), cg = (float)((int32_t)(g - a0) / 99824.0);
        if (a0 == a1 && a0 != l402 && ok == 1u && cg >= 0.0f && cg < 5.0f && c > 0.1f && c < 20.0f) { cs[ci++ & 7] = c; if (cn < 8) cn++; gs = cg; l402 = a0; }
        if (k < 3) usleep(10000); }
      if (cn >= 4) { float mx = 0; for (int k = 0; k < cn; k++) if (cs[k] > mx) mx = cs[k];
        float ab = mx + 0.7f; bud_ms = ab < 1.0f ? 1.0f : ab > 2.5f ? 2.5f : ab;
        bud_ms = corte_topo(pid, f, t, mx, bud_ms);
        if (t - tlog >= 10) { tlog = t; fprintf(f, "t=%d xrs sync: depois do portao max %.2f ms (8 amostras), portao %.2f ms, margem %.2f ms%s\n", t, mx, gs, bud_ms, ab > 2.5f ? " (teto 2,5)" : "");
        } } }
    else { cn = 0; ci = 0; }
    if (fabsf(bud_ms - bprev) > 0.05f) { fprintf(f, "t=%d xrs sync: margem do portao %.2f ms (%s)\n", t, bud_ms, cn >= 4 && tune_num("syncbud_auto", 1.0f) >= 0.5f ? "syncbud_auto: depois do portao + 0,7" : "fixa"); bprev = bud_ms; } }
  uint32_t w[3] = {A, T, (uint32_t)(bud_ms * 99824.0f)}, md = g_vs ? 0 : (uint32_t)g_sync_md;   /* (RC23) volta_fast */
  if (A) kernel_proc_copyin(pid, w, g_va + g_lp->off_ui + 404 * 4, 12);
  kernel_proc_copyin(pid, &md, g_va + g_lp->off_ui + 407 * 4, 4);
  { /* (RC19 corte_cam) scene cut from the game camera, decided in the gate (vg_sync_gate: words 422..449): 424 mode (live tune
     * corte_cam, default 1 = the jump seen at the previous gate, since the camera copied at the flip of N+1 is already N+2's;
     * 2 = the jump seen at the same gate; 0 = off, RC18), 425 cos of the angle limit (45 deg: the stick turns at most ~8 deg per
     * frame in the camera logs), 426 position limit 15 m per real frame (a fast vehicle moves ~2-3 m). Log on every cut. */
    int cmo = (int)tune_num("corte_cam", 1.0f); uint32_t cw[3]; float lim[2] = {0.7071f, 15.0f};
    cw[0] = (cmo == 1 || cmo == 2) && g_lp == &EXB ? (uint32_t)cmo : 0u;   /* XRS pipe only: in the combo/sync 12-13 lists the gmont does not run */ memcpy(&cw[1], &lim[0], 4); memcpy(&cw[2], &lim[1], 4);
    kernel_proc_copyin(pid, cw, g_va + g_lp->off_ui + 424 * 4, 12);
    static int cmp_ = -1; static uint32_t c423 = 0xffffffffu; uint32_t nc = 0;
    if (cw[0] != (uint32_t)cmp_) { cmp_ = (int)cw[0]; fprintf(f, "t=%d corte_cam=%u (%s)\n", t, cw[0], cw[0] == 1 ? "corte pela camera do jogo so em cutscene (faixas pretas), salto visto no portao anterior" : cw[0] == 2 ? "corte pela camera do jogo, salto do mesmo portao" : "desligado"); }
    if (!kernel_proc_copyout(pid, g_va + g_lp->off_ui + 423 * 4, &nc, 4)) { if (c423 != 0xffffffffu && nc != c423) fprintf(f, "t=%d corte de cena (camera do jogo): %u salto(s); so vale com faixas de cutscene na tela (sem faixas: ignorado, como a RC18)\n", t, nc - c423); c423 = nc; } }
  { uint32_t tl = g_sync_tol > 0 ? (uint32_t)g_sync_tol : 0; kernel_proc_copyin(pid, &tl, g_va + g_lp->off_ui + 414 * 4, 4); uint32_t mx = g_sync_mix > 0; kernel_proc_copyin(pid, &mx, g_va + g_lp->off_ui + 415 * 4, 4); uint32_t dl = g_sync_dil > 0 ? (uint32_t)g_sync_dil : 0; kernel_proc_copyin(pid, &dl, g_va + g_lp->off_ui + 416 * 4, 4); }
  { float sh[2] = {g_shut_ang, g_shut_cap}; kernel_proc_copyin(pid, sh, g_va + g_lp->off_ui + 499 * 4, 8);
    uint32_t sg = g_sync_guard > 0 ? (uint32_t)g_sync_guard : 0; kernel_proc_copyin(pid, &sg, g_va + g_lp->off_ui + 501 * 4, 4);
    static uint32_t sg_prev = 0xffffffffu; if (sg != sg_prev) { fprintf(f, "t=%d syncguard: %u (1 zona do HUD, 2 conferencia)\n", t, sg); sg_prev = sg; } } /* word 414: synctol (412-413 = 64-bit clock); 499 shutter angle, 500 maximum trail */
  { float ad = ad_tick(f, t);   /* (RC21) adaptive: 0 or the ceiling */
    uint64_t et = ad > 0 && ad < 12 ? (uint64_t)(ad * 1000.0 * g_tsc_mhz) : 0; /* early release */
    if (g_tsc_mhz > 0 && et != g_et_prev && !kernel_proc_copyin(pid, &et, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, early_ticks), 8)) { fprintf(f, "t=%d constancia: solta o jogo ate %.1f ms antes da troca\n", t, et ? ad : 0.0f); g_et_prev = et; } g_et_xrs = et; }
  if (g_sync_md > 0) {   /* per second: mid frames on time, skipped (N repeated) and the minimum slack */
    static uint32_t q9, q10; uint32_t c2[2] = {0, 0}, fm = 0, rs = 0xffffffffu;
    kernel_proc_copyout(pid, g_va + g_lp->off_ui + 409 * 4, c2, 8); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 417 * 4, &fm, 4);
    kernel_proc_copyin(pid, &rs, g_va + g_lp->off_ui + 417 * 4, 4);
    fprintf(f, "t=%d xrs s: a tempo %u, pulados %u, folga min %.2f ms\n", t, c2[0] - q9, c2[1] - q10, fm == 0xffffffffu ? 0.0 : (int32_t)(fm - 0x80000000u) / 99824.0);
    { g_st_sync = 1; g_st_ok = c2[0] - q9; g_st_skip = c2[1] - q10; g_st_slack = fm == 0xffffffffu ? 0.0f : (float)((int32_t)(fm - 0x80000000u) / 99824.0);
      g_st_skip10[g_st_i10 % 10] = g_st_skip; g_st_late10[g_st_i10 % 10] = g_st_slack < 0 ? 1 : 0; g_st_i10++;
      uint32_t m2[2] = {0, 0}; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &m2[0], 4); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 412 * 4, &m2[1], 4);
      struct timespec tq; clock_gettime(CLOCK_MONOTONIC, &tq); big_learn_sample((float)((int32_t)(m2[1] - m2[0]) / 99824.0), (uint64_t)tq.tv_sec * 1000 + tq.tv_nsec / 1000000);
      { /* (RC22) whole mid frame, one sample per second, every 10 s with the cuts in effect (a change of cuts starts a new mean) */
        static double es, em; static int en_, ee = -1; double d = (int32_t)(m2[1] - m2[0]) / 99824.0;
        if (ee != g_enx) { ee = g_enx; es = em = 0; en_ = 0; }
        if (g_mid_words[0] && d > 0 && d < 30) { g_m30 += d; g_m30n++; es += d; if (d > em) em = d; en_++; }
        if (en_ >= 10) { fprintf(f, "t=%d meio: media %.2f ms, max %.2f ms em %d s (enxuto %d)\n", t, es / en_, em, en_, g_enx); es = em = 0; en_ = 0; } } }
    { static int dl = 0; if (!dl && t >= 60 && dev_on("/data/lpz/diag_luz_on")) { dl = 1; diag_luz(pid, f, t); } }
    res_auto_tick(pid, f, t, c2[1] - q10, fm == 0xffffffffu ? 99.0 : (int32_t)(fm - 0x80000000u) / 99824.0);
    carga_tick(pid, f, t, c2[1] - q10, fm == 0xffffffffu ? 99.0 : (int32_t)(fm - 0x80000000u) / 99824.0);   /* (RC19) */
    txf_tick(pid, f, t);   /* (RC21) */ firme_tick(pid, f, t);
#ifdef LPZ_MIDPROF
#ifdef LPZ_TEST_CODE
#define MIDPROF_LOG_S 5
#else
#define MIDPROF_LOG_S 60   /* (RC18) public build: the per-pass line once a minute (same GPU list, shorter log) */
#endif
    { /* cost of each mid pass: sampled once a second; mean and maximum printed every 5 s */
      static double sm[72], mx[72]; static int ns; uint32_t ts[145]; int nn = g_midprof_n;
      if (nn > 0 && !kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &ts[0], 4) && !kernel_proc_copyout(pid, g_va + g_lp->off_ui + 520 * 4, &ts[1], 8 * nn)) {
        uint32_t prev = ts[0]; int ok = 1; double d[72];
        for (int j = 0; j < nn; j++) { uint32_t c = ts[1 + 2 * j]; d[j] = (int32_t)(c - prev) / 99824.0; if (d[j] < 0 || d[j] > 30) ok = 0; prev = c; }
        if (ok) { for (int j = 0; j < nn; j++) { sm[j] += d[j]; if (d[j] > mx[j]) mx[j] = d[j]; } ns++; }
        if ((t % MIDPROF_LOG_S == 0 || g_mp_force) && ns) { fprintf(f, "t=%d meio por passe%s (media/max ms, %d amostras):", t, g_mp_force ? (g_cg_hold ? " [carga: pausada]" : " [carga: antes da pausa]") : "", ns); g_mp_force = 0;
          for (int j = 0; j < nn; j++) { const struct lp_pass *p = &g_lp->passes[g_midprof_pass[j]]; uint32_t kr = fn_k_of(p);   /* (TEST90 WP1) kernel "2" by name */
            if (fn_name(kr)) fprintf(f, " %d:%s:%ux%u=%.2f/%.2f", g_midprof_pass[j], fn_name(kr), p->gx, p->gy, sm[j] / ns, mx[j]);
            else fprintf(f, " %d:k%d:%ux%u=%.2f/%.2f", g_midprof_pass[j], p->k, p->gx, p->gy, sm[j] / ns, mx[j]); }
          fprintf(f, "\n");
          if (g_lp == &EXL && g_cb_gp0 > 0) { double gs = 0, gm = 0; for (int j = 0; j < nn; j++) if (g_midprof_pass[j] >= g_cb_gp0 && g_midprof_pass[j] <= g_cb_gp0 + 5) { gs += sm[j] / ns; gm += mx[j]; }   /* (RC13) */
            fprintf(f, "t=%d Guard no combo (combo_guard %d): %.2f ms medio (soma dos max %.2f)\n", t, g_cb_guard, gs, gm); }
          if (g_lite_on && g_lp == &EXB) { double lt = 0; fprintf(f, "t=%d XRS Lite por passe (media/max ms):", t);   /* (TEST81-LITE) */
            for (int j = 0; j < nn; j++) { const struct lp_pass *p = &g_lp->passes[g_midprof_pass[j]];
              if (p->k >= LT_K0 && p->k < LT2_K0 + LT2_NK) { fprintf(f, " %s=%.2f/%.2f", lt_name(p->k) + 3, sm[j] / ns, mx[j]); lt += sm[j] / ns; } else if (g_lite_on & 2) { fprintf(f, " k%u=%.2f/%.2f", p->k, sm[j] / ns, mx[j]); lt += sm[j] / ns; } }   /* (TEST86-LITE) + the kept XRS passes of "Lite + XRS" (rg, decb, gmont) */
            fprintf(f, " | Lite%s %.2f ms\n", g_lite_on & 2 ? " + XRS (sem vg_ext/hud/icones)" : "", lt); lt_log_camera(pid, f, t); }   /* (TEST84-LITE) */
          for (int j = 0; j < nn; j++) { sm[j] = 0; mx[j] = 0; }
          ns = 0; }
      }
    }
#endif
    q9 = c2[0]; q10 = c2[1];
  }
  { static int sd; if (!sd && t >= 60) { sd = 1; float sx = 0, sg = 0; kernel_proc_copyout(pid, BASE + 0xd799844ULL, &sx, 4); kernel_proc_copyout(pid, BASE + 0xbe86bb8ULL, &sg, 4);
      fprintf(f, "t=%d sombra do sol: fator do jogo %.3f, em uso %.3f (so leitura)\n", t, sx, sg); } }   /* (RC21d) the cascade split distances are multiplied by it */
  if (t % 5 == 0 && g_sync_md > 0) {
    static uint32_t p9, p10; uint32_t c[3] = {0, 0, 0}; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 409 * 4, c, 12);
    uint32_t a = c[0] - p9, b = c[1] - p10; p9 = c[0]; p10 = c[1]; if (a < 100000u && b < 100000u) { g_rep_ok += a; g_rep_bad += b; }   /* (RC21d) for LPZ_report.txt */
    uint32_t m2[2] = {0, 0}; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 402 * 4, &m2[0], 4); kernel_proc_copyout(pid, g_va + g_lp->off_ui + 412 * 4, &m2[1], 4);
    fprintf(f, "t=%d xrs sync [%s]: a tempo %u, fora %u (%.0f%%), ultima folga %.2f ms, custo do meio %.2f ms (grade2 %d), grade A=%u (%d carimbos)\n", t, g_lp == &EXL ? (g_cb_var == 3 ? "lsl-sync" : g_cb_var == 2 ? "mg-sync" : g_cb_var ? "combo-mg" : "combo") : "XRS", a, b, a + b ? 100.0 * a / (a + b) : 0.0, (int32_t)c[2] / 99824.0, (int32_t)(m2[1] - m2[0]) / 99824.0, g_grade2, A, n);
    { float sp[3] = {0, 0, 0}; kernel_proc_copyout(pid, g_va + g_lp->off_ui + 496 * 4, sp, 12); fprintf(f, "t=%d shutter: angulo %.2f, acompanhado (%.1f, %.1f) px, forca %.2f\n", t, g_shut_ang, sp[0], sp[1], sp[2]); }
  }
}
static uint32_t g_rebuild_n;   /* how many times the lists were rebuilt */
static int lsfg_rebuild(pid_t pid, FILE *f, struct mh_state *s) {
  g_rebuild_n++;
  uint64_t tbl_bytes = 2ULL * LP_NVAR * g_lp->npasses * (uint64_t)g_lp->table_sz;
  uint8_t *tables = calloc(1, tbl_bytes), *streams = calloc(1, 8 * MH_STREAM_SLOT);
  if (!tables || !streams) { free(tables); free(streams); return 0; }
  b2_prep(0);   /* (TEST92-BLUR2) mbl2r only with block XC3 in memory */
  for (int k = 0; k < 2; k++) for (int h = 0; h < LP_NVAR; h++) for (uint32_t p = 0; p < g_lp->npasses; p++)
    lp_build_table((uint32_t *)(tables + ((uint64_t)(k * LP_NVAR + h) * g_lp->npasses + p) * (uint64_t)g_lp->table_sz), &g_lp->passes[p], k);
  /* With frame generation on, pause before rewriting tables and lists in place: the "game only" list does not
   * use these descriptors, and after 3 of them no normal list is running. A failed upload leaves generation
   * paused (g_rb_hold) and the loop retries (from thegl0w). */
  if ((lp_out_small() || g_rb_force) && s->stage == 5) {   /* (RC25) g_rb_force: meio_leve changes the real list */
    int32_t z = 0; uint32_t s0 = 0, s1 = 0; int i;
    kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fg_on), 4); g_rb_hold = 1;
    kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, solo_frames), &s0, 4);
    for (i = 0; i < 50; i++) { usleep(10000); kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, solo_frames), &s1, 4); if (s1 - s0 >= 3) break; }
    usleep(20000);
    fprintf(f, "  refazer: frame gen em pausa (%u quadros so do jogo em %d0 ms)\n", s1 - s0, i + 1);
  }
  if (g_native && (!g_ext_addr[0] || !g_ext_addr[1])) {   /* vectors or depth dropped (outside the map): nothing to run */
    if (s->stage == 5) g_rb_hold = 1;
    fprintf(f, "  refazer: sem vetores ou profundidade validos, frame gen fica em pausa (nova busca em 5 s)\n");
    free(tables); free(streams); return 0;
  }
  int ok = upload(pid, g_va + g_lp->off_tables, tables, tbl_bytes, f, "tabelas") == 0;
  if (ok && g_lp->need_ext) {                            /* the size of the game texture goes into the lists (push constants) */
    for (int k = 0; k < 2; k++) {
      uint32_t ovn;
      for (int h = 0; h < LP_NVAR; h++) { int slot = k * LP_NVAR + h;
        s->slot_words[slot] = lp_build_stream((uint32_t *)(streams + slot * MH_STREAM_SLOT), k, h, 0, s->slot_ov[slot], &ovn, s->slot_cap[slot]); }
      s->slot_words[6 + k] = lp_build_stream((uint32_t *)(streams + (6 + k) * MH_STREAM_SLOT), k, 0, 1, s->slot_ov[6 + k], &ovn, s->slot_cap[6 + k]);
    }
#ifdef LPZ_G6
    if (g6_base) for (int i = 0; i < 8; ++i) if (!s->slot_words[i]) ok = 0;
#endif
    if (ok) ok = upload(pid, g_va + g_lp->off_stream, streams, 8 * MH_STREAM_SLOT, f, "listas") == 0;
    if (ok && s->pipe_kind == 9) lp_dbl_setup(pid, f, s);
    if (ok) pipe_publish(pid, s);
  }
  free(tables); free(streams);
  if (g_rb_hold) {
    if (ok) { g_rb_hold = 0; apply_live(pid); }   /* complete: frame generation resumes as the menu says */
    else fprintf(f, "  refazer falhou: frame gen fica em pausa, nova tentativa em 5 s\n");
  }
  return ok;
}
/* Vector copy: once the hook has its area, pass the destinations and enable the copy; with copies arriving,
 * the XRS vector descriptor is pointed at the copy (data + metadata, same offset) and the lists are rebuilt.
 * If a texture scan brings the game's descriptor back, apply again; a changed vector texture reconfigures. */
static uint64_t g_vc_mdst, g_vc_src, g_vc_t; static uint64_t g_vc_lastn;
static int g_vc_try, g_vc_reset; static uint32_t g_vc_best, g_vc_carry;   /* (80) g_vc_best: reference in use (fase 2); g_vc_carry: kept across a pipe switch */
static uint32_t g_vc_orig[8]; static int g_vc_have; /* g_vc_orig: the game's descriptor, so a mode switch can undo the copy; g_vc_fase: 2 = on the copy, 3 = game vectors */
/* (RC25c) Lossless / MihawkGen in XRS Sync timing (EXL, g_cb_var 2 or 3): vg_ext writes the Guard's own counters, never the XRS ones the
 * injector reads. Those words keep whatever the memory had: 0 when the game opens on this engine (the sweep then waited for samples
 * forever and the veil stayed on), old clean numbers after a live switch (it looked measured). No measurement here: */
static int sy_nomet(void) { return g_lp == &EXL && g_cb_var >= 2; }
static void vc_save_ref(unsigned k, unsigned n) {   /* (79) kept for the next session (only when it changes) */
  if (!g_rapido || (g_lp == &LG50 && !g_lsv_meas) || sy_nomet()) return;   /* (RC21e) */ unsigned ok = 0, on = 0; FILE *rf = fopen("/data/lpz/xrs_referencia.txt", "r");
  if (rf) { if (fscanf(rf, "%u %u", &ok, &on) != 2) ok = 0; fclose(rf); }
  if (ok == k && on == n) return;
  rf = fopen("/data/lpz/xrs_referencia.txt", "w"); if (rf) { fprintf(rf, "%u %u\n", k, n); fclose(rf); } }
/* (RC24) live switch of the hook (tune gancho): the hook going in is left idle until the next reset of the vectors' memory (the start
 * of their life in the frame), so no frame gets a copy at another point. */
static void gancho_tick(pid_t pid, FILE *f, struct mh_state *s, int t) {
  int g = gancho_want(); if (g_sub_rc != 0 || !g_sub_stg) return;
  if (g != 2 && (g != 0) != g_sub_im) {   /* (RC25b) that hook is in the other image */
    static int told = -1; if (told != g) { told = g; fprintf(f, "t=%d gancho %d: so vale na proxima abertura do jogo (um codigo por sessao); fica o %d\n", t, g, g_gancho); } g = g_gancho; }
  if (g != g_gancho) {
    sub_meas_stop(pid, 0); int old = g_gancho; uint32_t z = 0, n; uint64_t z8 = 0, e = g_sub_orig; write_code(pid, MH_SHR_GOT, &e, 8); usleep(2000);   /* the game's own function in between: nothing of ours runs */
    uint32_t r[3] = {0, 0, 0}; SUBR(ref_n, r); n = r[1] > r[2] ? r[1] : r[2]; if (n > 16) n = 16;
    int32_t cw = g < 2 && g_vc_dst ? 2 : 0; SUBW(cp_want, cw);
    if (g & 1) { SUBW(q.pend, z8); SUBW(q.n, r[1]); SUBW(q.lim, z); } else if (g == 0) { SUBW(pend_cb, z8); SUBW(ref_n, n); }
    if (old >= 2 && g < 2) { g_vc_carry = g_vc_best; g_vc_reset = 1; }
    g_gancho = g; e = sub_entry(g); int rc = g == 2 ? 0 : write_code(pid, MH_SHR_GOT, &e, 8);
    fprintf(f, "t=%d gancho: %d -> %d rc=%d (%s)\n", t, old, g, rc, g == 2 ? "funcao do jogo de volta, sem copia dos vetores" : g == 3 ? "novo, sem a copia dos vetores" : g ? "novo, sem escrita por chamada" : "o da RC22"); }
  if (g >= 2 && g_vc_fase != 3) { g_vc_fase = 3;
    if (g_vc_dst && g_vc_have && g_ext_desc[0][0] == (uint32_t)(g_vc_dst >> 8)) { memcpy(g_ext_desc[0], g_vc_orig, sizeof g_vc_orig); int r = lsfg_rebuild(pid, f, s);
      fprintf(f, "t=%d gancho %d: XRS nos vetores do jogo (refeito ok=%d)\n", t, g, r); } }
  /* register filter of hook 1: on once a clean reference is chosen; every probe (15 s) looks at all registers again */
  uint32_t o[2] = {0, 0}, on; SUBR(out_n, o);
  if (o[0] && !g_flt_bad) { g_flt_bad = 1; fprintf(f, "t=%d gancho: referencia fora dos registradores de compute (reg %#x): filtro desligado nesta sessao\n", t, o[1]); }
  on = (g_vc_fase == 2 || g == 3) && !g_flt_bad; SUBW(flt_on, on);
  sub_meas_log(f, t); }
static void vcopy_tick(pid_t pid, FILE *f, struct mh_state *s, int t, uint32_t lx, uint32_t smp) {
  if (g_sub_rc != 0 || !g_sub_stg || g_gancho >= 2) return;
  const int sy = sy_nomet();   /* (RC25c) */
  const int lsv = g_lp == &LG50 && g_lsv_area;   /* (RC21e) the copy for the Guard of the Lossless engine in HDR */
  uint64_t A = g_sub_stg + MH_SUB_DATA;
  /* (RC3) the copy without CP_SYNC (async, default): with CP_SYNC the CP held the game's queue for the whole copy (tester: game
   * frames late 14% -> 32%). tune.txt "copia_sync 1" = the old blocking copy, live; garbage after the copy with async on for 2
   * checks in a row = back to sync for the session. */
  static int vc_async_off = 0, vc_async_log = -1, vc_ag = 0;
  int32_t asy = (tune_num("copia_sync", 0.0f) >= 0.5f || vc_async_off) ? 0 : 1;
  kernel_proc_copyin(pid, &asy, A + __builtin_offsetof(struct sub_area, cp_async), 4);
  if (asy != vc_async_log) { fprintf(f, "t=%d copia dos vetores: %s\n", t, asy ? "assincrona (sem CP_SYNC)" : "sincrona"); vc_async_log = asy; }
  struct { uint64_t cp_va, cp_size, cp_src, cp_dst, cp_len, cp_msrc, cp_mdst, cp_mlen, cp_n, cp_skip, cp_frame, cp_badcur; int64_t ph; int32_t rc, want; uint64_t size2, align; int32_t rc2, pad; } c;
  _Static_assert(sizeof c == 136, "copia: layout");
  if (kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, cp_va), &c, sizeof c)) return;
  uint64_t d0 = g_ext_addr[0], m0 = (uint64_t)(g_ext_desc[0][7] & 0x00ffffffu) << 16;
  if (g_vc_src && d0 != g_vc_src) {   /* texture changed: stop and reconfigure */
    int32_t z = 0; kernel_proc_copyin(pid, &z, A + __builtin_offsetof(struct sub_area, cp_want), 4);
    fprintf(f, "t=%d copia dos vetores: textura trocou (%#lx -> %#lx), reconfigurando\n", t, g_vc_src, d0); g_vc_src = 0; g_vc_dst = 0; g_vc_reset = 1; return; }   /* start from scratch */
  if (!g_vc_dst && d0 && m0 > d0) {
    /* Copy area inside the XRS area: images 8..11 of the EX pipe are only used by the diagnostic capture.
     * Same offset within 2 MiB as the game's vectors (data + metadata together). */
    uint64_t len = m0 - d0, need = len + 0x40000;
    uint64_t r0 = 0, r1 = 0;
    if (lsv) { r0 = g_va + lsv_start(); r1 = g_va + LSV_TOTAL; }   /* (RC21e) */
    else if (!g_lp || g_lp->nimages <= 11 || g_lp->images[8].size != 0x3c0000 || g_lp->images[11].off != g_lp->images[8].off + 3 * 0x3c0000) {
      if (t - (int)g_vc_t >= 30) { fprintf(f, "t=%d copia dos vetores: este pipe nao tem a area livre esperada\n", t); g_vc_t = (uint64_t)t; } g_sub_fail = 2; return; }
    if (!lsv) { r0 = g_va + g_lp->off_images + g_lp->images[8].off; r1 = r0 + 4 * 0x3c0000; }
    uint64_t dst = (r0 & ~0x1fffffULL) | (d0 & 0x1fffff); if (dst < r0) dst += 0x200000;
    if (dst + need > r1) { if (t - (int)g_vc_t >= 30) { fprintf(f, "t=%d copia dos vetores: textura %#lx grande demais (%#lx) para a area %#lx..%#lx\n", t, d0, need, r0, r1); g_vc_t = (uint64_t)t; } g_sub_fail = 2; return; }
    g_sub_fail = 0;
    uint64_t v[8] = {r0, r1 - r0, d0, dst, len, m0, dst + len, 0x40000};
    kernel_proc_copyin(pid, v, A + __builtin_offsetof(struct sub_area, cp_va), sizeof v);
    uint64_t mk = dst + need; kernel_proc_copyin(pid, &mk, A + __builtin_offsetof(struct sub_area, cp_mark), 8);
    int32_t two = 2; kernel_proc_copyin(pid, &two, A + __builtin_offsetof(struct sub_area, cp_want), 4);
    g_vc_src = d0; g_vc_dst = dst; g_vc_mdst = dst + len; g_vc_lastn = c.cp_n;
    fprintf(f, "t=%d copia dos vetores: na area do XRS %#lx..%#lx, ligada (%#lx + %#lx -> %#lx, metadados %#lx -> %#lx)\n", t, r0, r1, d0, len, dst, m0, dst + len); return; }
  if (!g_vc_dst || c.want != 2) { static int32_t w_prev = -1; if (g_vc_dst && c.want != w_prev) { fprintf(f, "t=%d copia dos vetores: estado %d (cursor estranho %lu)\n", t, c.want, c.cp_badcur); w_prev = c.want; } return; }
  /* Sweep: XRS reads the copy; K (calls after the reset, in the same list) moves in 24 steps of 3 s, measuring
   * the garbage (e[6] of vg_ext) at each. Keep the cleanest K; if none is below 0.5%, give XRS the game's vectors. */
  static uint32_t orig[8], kv[24], best_k; static float lxr[24]; static int fase = 0, j = 0, t_j = 0, have_orig = 0, t3 = 0, w3 = 10, t_ok = 0, ruim = 0; static uint32_t rb_ok = 0;   /* w3: wait before a new sweep (doubles on each failure); rb_ok: lists rebuilt with the copy applied */
  /* (RC18) tune "vc_firme" (live, default 1; 0 = the RC17 rule): a 1-2 s garbage peak never starts a sweep, and while the game
   * emits fewer references per frame than at the last clean result (story shootout: 2 instead of 16) the copy stays on the last
   * clean reference instead of sweeping 2..1 and giving up to the game's live vectors (they snow). kgood/ngood: last clean K and
   * the reference count it was found with; hold: 1 = count low, 2 = count back, the saved K is checked 1 s. */
  static uint32_t kgood = 0, ngood = 0; static int hold = 0, t_h = 0, t_low = 0, ruim3 = 0, from3 = 0, firme_log = -1;
  int firme = tune_num("vc_firme", 1.0f) >= 0.5f;
  /* (RC19) the LPZ menu open (the game may be paused behind it): the reference count is not the game's normal one, so nothing about
   * the reference changes and no count from now is ever kept (the RC18 copy stayed on ref 5 after the menu: hair snowed) */
  int vmenu = g_menu_open || g_big; static int t_pr = -100, t_vm = -100;
  g_volta = tune_num("volta_menu", 1.0f) >= 0.5f; if (vmenu) t_vm = t;   /* (RC23) volta_fast */
  if (g_vs_log) { g_vs_log = 0; fprintf(f, "t=%d copia dos vetores: menu fechado com a copia parada: meio sem vetor ate a copia voltar (%s)\n", t, g_vs ? "agora" : "ja voltou"); }
  /* in hold: the clean K if this frame has it, else the last reference there is (after a missing one no copy happens and XRS would
   * read stale vectors; a dirty copy is caught by vg_ext and the mid frame goes without vector, as during any peak) */
#define VC_HK() (R.ref_last_n && R.ref_last_n < kgood ? R.ref_last_n : kgood)
  /* (RC19) the largest count seen and its clean reference survive a sweep made in a scene with fewer references (an engine switch
   * at t=1197 swept with 5 and kept 5 until t=1440: bursts of 6-20 skips/s). Such a sweep counts only while the count stays low:
   * the copy stays on the swept reference, the good one stays kgood and comes back (tested 1 s) as soon as the count returns.
   * kmax_drop: the good one had garbage when it came back, so the next sweep result is the new good one. */
  static uint32_t kmax = 0, nmax = 0, n_sw = 0; static int kmax_drop = 0;   /* n_sw: the whole-frame count when the sweep started */
#define VC_SETGOOD(K_, N_) do { uint32_t k_ = (K_), n_ = (N_); \
    if (!firme || !kmax || kmax_drop || n_ >= nmax) { kgood = k_; ngood = n_; kmax = k_; nmax = n_; kmax_drop = 0; } \
    else { kgood = kmax; ngood = nmax; hold = 1; t_low = t; fprintf(f, "t=%d copia dos vetores: busca com %u referencias vale so ate a contagem voltar a %u: a referencia boa %u fica guardada\n", t, n_, nmax, kmax); } } while (0)
  if (firme != firme_log) { fprintf(f, "t=%d copia dos vetores: vc_firme %d (%s)\n", t, firme, firme ? "pico curto nao varre, contagem baixa fica na referencia boa" : "regra antiga"); firme_log = firme; }
  if (g_vc_reset) { g_vc_reset = 0; fase = 0; j = 0; g_vc_try = 0; have_orig = 0; ruim = 0; w3 = 10; hold = 0; ruim3 = 0; from3 = 0; }   /* mode switch: the hook was reinstalled in the new area, the copy starts over */
  struct { uint64_t hit_cb; uint32_t after, after_last, cp_k, cp_kdone; } h;
  if (kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, hit_cb), &h, sizeof h)) return;
  struct { uint32_t ref_n, ref_last_n, ref_r, ref_done; uint64_t pend_cb, scans; uint64_t cb[16]; uint32_t reg[16], pos[16]; } R;
  uint64_t hi_now = 0; kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, hi), &hi_now, 8);
  if (kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, ref_n), &R, sizeof R)) return;
  static int nsteps = 24, vc_fromfile = 0;
  float r_now = sy ? 0.0f : smp ? (float)lx / (float)smp : 1.0f;   /* (RC25c) sy: only references the XRS measured get here (below) */
  /* (TEST82) the garbage is measured by vg_ext in the MID list: with frame gen off (saved Off in the menu) it never runs, smp = 0
   * and every K read as 100% garbage (TEST81-LITE log: the whole sweep failed and XRS fell back to the game's vectors). Wait instead. */
  if ((fase == 0 || fase == 1) && (!g_set.fg || (!smp && !sy))) { static int t_wf = -100; if (t - t_wf >= 30) { t_wf = t; fprintf(f, "t=%d copia dos vetores: varredura esperando o quadro do meio rodar (frame gen %s)\n", t, g_set.fg ? "ligada, sem amostras" : "desligada"); }
    if (fase == 1) t_j = t; return; }
  if (fase == 0) {
    if (!hi_now || !R.ref_last_n) { static int t_w = -100; if (t - t_w >= 10) { t_w = t; fprintf(f, "t=%d copia dos vetores: esperando referencias (faixa %s, %u no ultimo quadro, %lu tabelas olhadas)\n", t, hi_now ? "ok" : "ainda nao", R.ref_last_n, R.scans); } return; }
    if (firme && R.ref_r) { uint32_t on = 1; kernel_proc_copyin(pid, &on, A + __builtin_offsetof(struct sub_area, ref_probe), 4); usleep(120000);   /* (RC19) the count of the whole frame (the search alone stops at the old ref_r) */
      kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, ref_n), &R, sizeof R); on = 0; kernel_proc_copyin(pid, &on, A + __builtin_offsetof(struct sub_area, ref_probe), 4); }
    n_sw = R.ref_last_n;
    fprintf(f, "t=%d copia dos vetores: %u referencias ao descritor dos vetores por quadro:", t, R.ref_last_n);
    for (uint32_t q = 0; q < R.ref_last_n && q < 16; q++) fprintf(f, " [%u] lista %s reg %#x pos %u", q + 1, R.cb[q] == h.hit_cb ? "do reinicio" : "outra", R.reg[q], R.pos[q]);
    fprintf(f, "\n");
    if (lsv && !g_lsv_meas) {   /* (RC21e) garbage not measured (the XRS counter kernel did not fit): only a reference XRS already measured clean, with the same count; else no vectors */
      unsigned fk = 0, fn = 0, nn = R.ref_last_n < 16 ? R.ref_last_n : 16; FILE *rf = fopen("/data/lpz/xrs_referencia.txt", "r");
      if (rf) { if (fscanf(rf, "%u %u", &fk, &fn) != 2) fk = 0; fclose(rf); }
      if (!fk || fn != nn || fk > nn) { static int t_s = -100; g_vc_fase = 0; g_vc_carry = 0;
        if (t - t_s >= 10) { t_s = t; fprintf(f, "t=%d ls_hdr_vet: sem referencia medida pelo XRS para %u referencias no quadro (salva %u de %u): Guard segue sem vetores\n", t, nn, fk, fn); }
        return; }
      g_vc_carry = fk; fprintf(f, "t=%d ls_hdr_vet: copia na referencia %u (de %u), a que o XRS mediu limpa; o pacote do Lossless nao mede o lixo\n", t, fk, fn); }
    if (sy && !(kgood && R.ref_last_n < ngood)) {   /* (RC25c) nothing is measured on this engine: only a reference the XRS measured clean, from this session or (same count) saved */
      unsigned fk = g_vc_carry ? g_vc_carry : kgood, fn = 0, nn = R.ref_last_n < 16 ? R.ref_last_n : 16;
      if (!fk) { FILE *rf = fopen("/data/lpz/xrs_referencia.txt", "r"); if (rf) { if (fscanf(rf, "%u %u", &fk, &fn) != 2 || fn != nn) fk = 0; fclose(rf); } }
      if (!fk || fk > nn) { static int t_s = -100; if (t - t_s >= 30) { t_s = t; fprintf(f, "t=%d copia dos vetores: sem referencia medida pelo XRS para %u referencias: o Guard segue %s\n", t, nn, g_hdr_now ? "sem vetores (HDR)" : "nos vetores do jogo, como no Lossless avulso"); } return; }
      g_vc_carry = fk; fprintf(f, "t=%d copia dos vetores: referencia %u (de %u) que o XRS mediu limpa; este motor nao mede o lixo\n", t, fk, nn); }
    if (!have_orig) { memcpy(orig, g_ext_desc[0], sizeof orig); memcpy(g_vc_orig, g_ext_desc[0], sizeof g_vc_orig); g_vc_have = 1; have_orig = 1; }
    g_ext_desc[0][0] = (uint32_t)(g_vc_dst >> 8); g_ext_desc[0][1] = (g_ext_desc[0][1] & ~0xffu) | (uint32_t)((g_vc_dst >> 40) & 0xff);
    g_ext_desc[0][7] = (g_ext_desc[0][7] & ~0x00ffffffu) | (uint32_t)((g_vc_mdst >> 16) & 0x00ffffffu);
    int r = lsfg_rebuild(pid, f, s); rb_ok = g_rebuild_n;   /* a rebuild during the sweep forces a re-apply */
    if (firme && vmenu) { static int t_wm = -100; if (t - t_wm >= 10) { t_wm = t; fprintf(f, "t=%d copia dos vetores: menu aberto, varredura espera\n", t); } return; }   /* (RC19) */
    if (firme && kgood && R.ref_last_n < ngood) {   /* (RC18) count low: no sweep, the copy on the last clean reference */
      uint32_t off = 0xffffffffu; kernel_proc_copyin(pid, &off, A + __builtin_offsetof(struct sub_area, cp_k), 4);
      best_k = VC_HK(); nsteps = (int)ngood; kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4);
      g_vc_carry = 0; from3 = 0; fase = g_vc_fase = 2; g_vc_best = kgood; t_ok = t; ruim = 0; hold = 1; t_low = t;
      fprintf(f, "t=%d copia dos vetores: so %u referencias no quadro (boa com %u): sem varredura, fica na copia com a referencia %u (refeito ok=%d)\n", t, R.ref_last_n, ngood, best_k, r);
      return; }
    nsteps = (int)(R.ref_last_n < 16 ? R.ref_last_n : 16); for (int q = 0; q < nsteps; q++) kv[q] = (uint32_t)(nsteps - q);   /* top down: stop at the first with garbage */
    g_vc_try = nsteps >= 12 ? 1 : 0; if (g_vc_try) kv[0] = (uint32_t)(nsteps - 4);   /* try the usual value first (2 s); with garbage, do the full sweep */
    vc_fromfile = 0;
    if (g_vc_carry && (int)g_vc_carry <= nsteps) { g_vc_try = 1; kv[0] = g_vc_carry; vc_fromfile = 1;   /* (80) same game list: the reference from before the switch, checked 1 s */
      fprintf(f, "t=%d copia dos vetores: referencia %u mantida da troca: testada primeiro, 1 s\n", t, g_vc_carry); }
    else if (g_rapido) { unsigned fk = 0, fn = 0; FILE *rf = fopen("/data/lpz/xrs_referencia.txt", "r");   /* (79) last clean reference (any session) */
      if (rf) { if (fscanf(rf, "%u %u", &fk, &fn) != 2) fk = 0; fclose(rf); }
      if (fk >= 1 && (int)fk <= nsteps && (int)fn == nsteps) { g_vc_try = 1; kv[0] = fk; vc_fromfile = 1;
        fprintf(f, "t=%d copia dos vetores: referencia salva %u (de %u): testada primeiro, 1 s\n", t, fk, fn); } }
    { uint32_t off = 0xffffffffu; kernel_proc_copyin(pid, &off, A + __builtin_offsetof(struct sub_area, cp_k), 4); }   /* K by count is cleared */
    g_vc_carry = 0; j = 0; kernel_proc_copyin(pid, &kv[0], A + __builtin_offsetof(struct sub_area, ref_r), 4); t_j = t; fase = 1;
    fprintf(f, "t=%d copia dos vetores: VARREDURA (XRS lendo a copia, refeito ok=%d): copia depois da referencia %d..1, 2 s cada, para no 1o com lixo\n", t, r, nsteps);
    return; }
  if (fase == 1) {
    if (firme && vmenu) { t_j = t; return; }   /* (RC19) menu open: the step is measured again after it closes */
    if (firme && kgood && R.ref_last_n < ngood && R.ref_last_n < kv[j]) {   /* (RC18) the count dropped during the sweep: stop it, hold the last clean reference. (RC19) only when the step's reference is missing: the count is cut at the step (sub.c) */
      best_k = VC_HK(); kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4); g_vc_try = 0; from3 = 0;
      fase = g_vc_fase = 2; g_vc_best = kgood; t_ok = t; ruim = 0; hold = 1; t_low = t;
      fprintf(f, "t=%d copia dos vetores: so %u referencias no quadro (boa com %u): varredura parada, fica na referencia %u\n", t, R.ref_last_n, ngood, best_k); return; }
    int need = (g_vc_try && vc_fromfile) ? 1 : 2;   /* (79) the saved reference: 1 sample (1 s); the fase-2 watchdog still drops it after 4 bad seconds */
    if (t - t_j < need) { if (t - t_j >= 1) lxr[j] = r_now; return; }
    if (need == 1) lxr[j] = r_now; else if (r_now < lxr[j]) lxr[j] = r_now;
    fprintf(f, "t=%d  varredura: depois da referencia %u (copias feitas %u, %u refs no quadro): lixo %.1f%%\n", t, kv[j], R.ref_done, R.ref_last_n, lxr[j] * 100.f);
    if (g_vc_try) { g_vc_try = 0;
      if (lxr[0] < 0.005f) { best_k = kv[0]; kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4); fase = g_vc_fase = 2; t_ok = t; g_vc_best = best_k;
        fprintf(f, "t=%d copia dos vetores: palpite %u limpo (%.2f%% de lixo): XRS FICA NA COPIA (sem varredura)\n", t, best_k, lxr[0] * 100.f); VC_SETGOOD(best_k, firme && n_sw ? (R.ref_last_n > n_sw ? R.ref_last_n : n_sw) : R.ref_last_n > (uint32_t)nsteps ? R.ref_last_n : (uint32_t)nsteps);   /* (RC19) the count is the whole frame's (nsteps is cut at the lower edge of the clean range) */ from3 = 0; vc_save_ref(best_k, (unsigned)nsteps); return; }
      if (firme && from3 && ruim3 < 4) {   /* (RC18) the saved reference checked from fase 3 is dirty and the game's garbage did not last: back to fase 3, no sweep */
        from3 = 0; memcpy(g_ext_desc[0], orig, sizeof orig); int r = lsfg_rebuild(pid, f, s); fase = g_vc_fase = 3; t3 = t; w3 = w3 < 60 ? w3 * 2 : 120;
        fprintf(f, "t=%d copia dos vetores: referencia salva %u com lixo (%.1f%%): continua nos vetores do jogo, nova tentativa em %d s (refeito ok=%d)\n", t, kv[0], lxr[0] * 100.f, w3, r); return; }
      from3 = 0;
      for (int q = 0; q < nsteps; q++) kv[q] = (uint32_t)(nsteps - q);
      fprintf(f, "t=%d copia dos vetores: palpite com lixo: varredura inteira\n", t);
      j = 0; kernel_proc_copyin(pid, &kv[0], A + __builtin_offsetof(struct sub_area, ref_r), 4); t_j = t; return; }
    if (j >= 1 && lxr[j] >= 0.005f && lxr[j - 1] < 0.005f) nsteps = j + 1;   /* found the lower edge of the clean range */
    if (++j < nsteps) { kernel_proc_copyin(pid, &kv[j], A + __builtin_offsetof(struct sub_area, ref_r), 4); t_j = t; return; }
    int b = 0; for (int q = 1; q < nsteps; q++) if (lxr[q] < lxr[b]) b = q;
    { int bs = -1, bl = 0;   /* the MIDDLE of the largest clean range */
      for (int q = 0; q < nsteps;) { if (lxr[q] >= 0.005f) { q++; continue; } int e = q; while (e < nsteps && lxr[e] < 0.005f) e++; if (e - q > bl) { bl = e - q; bs = q; } q = e; }
      if (bs >= 0) b = bs + bl / 2; }
    best_k = kv[b]; kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4); fase = g_vc_fase = 2; t_ok = t; g_vc_best = lxr[b] < 0.005f ? best_k : 0;
    if (lxr[b] < 0.005f) { fprintf(f, "t=%d copia dos vetores: referencia %u limpa (%.2f%% de lixo): XRS FICA NA COPIA\n", t, best_k, lxr[b] * 100.f); VC_SETGOOD(best_k, firme && n_sw ? (R.ref_last_n > n_sw ? R.ref_last_n : n_sw) : R.ref_last_n > (uint32_t)nsteps ? R.ref_last_n : (uint32_t)nsteps);   /* (RC19) the count is the whole frame's (nsteps is cut at the lower edge of the clean range) */ vc_save_ref(best_k, (unsigned)nsteps); }
    else { if (asy) { vc_async_off = 1; fprintf(f, "t=%d copia dos vetores: lixo com copia assincrona -> volta a sincrona\n", t); }
           memcpy(g_ext_desc[0], orig, sizeof orig); int r = lsfg_rebuild(pid, f, s);
           fprintf(f, "t=%d copia dos vetores: nenhum K limpo (melhor referencia %u com %.1f%%): XRS volta aos vetores do jogo (refeito ok=%d)\n", t, best_k, lxr[b] * 100.f, r); fase = g_vc_fase = 3; t3 = t; w3 = w3 < 60 ? w3 * 2 : 120; }   /* 20, 40, 80, 120 s */
    return; }
  if (fase == 2) {   /* on the copy: if a scan brought the game's descriptor back, apply again */
    if (firme && kgood && ngood) {   /* (RC18) */
      if (vmenu) { if (hold) t_low = t; ruim = 0; vc_ag = 0; goto vc_desc; }   /* (RC19) menu open: reference kept, nothing counted */
      /* (RC19) on a lower reference the hook only searches up to it (sub.c: ref_n < ref_r), so the count can never read above it: with
       * the count stuck at that reference, every 2 s the hook counts the whole frame for ~0.1 s (sub_area.ref_probe; the copy does not
       * move) and the real count is read (RC18 stayed on ref 5). A real low count (the game draws 5 references) keeps the last one */
      if (R.ref_last_n >= best_k && t - t_pr >= (hold && best_k < kgood ? 2 : ngood >= 16 ? 60 : 15)) { uint32_t on = 1, n2 = 0; t_pr = t;   /* the copy stays where it is; on the good one: every 15 s (a sweep made in a low scene learns that more references came) */
        kernel_proc_copyin(pid, &on, A + __builtin_offsetof(struct sub_area, ref_probe), 4); usleep(120000);   /* >= 2 frame starts at 30 */
        kernel_proc_copyout(pid, A + __builtin_offsetof(struct sub_area, ref_last_n), &n2, 4); on = 0;
        kernel_proc_copyin(pid, &on, A + __builtin_offsetof(struct sub_area, ref_probe), 4);
        R.ref_last_n = n2;   /* n2 >= kgood: the clean reference exists again -> below: back to it at once and tested 1 s */
        if (n2 > ngood && n2 <= 16 && !sy) { fprintf(f, "t=%d copia dos vetores: %u referencias no quadro (a busca achou %u): busca nova\n", t, n2, ngood); hold = 0; fase = 0; g_vc_carry = 0; return; } }
      int low = R.ref_last_n < kgood;   /* (RC19) the clean reference exists in the frame: back to it at once */
      if (low && hold && t - t_low >= 120) { fprintf(f, "t=%d copia dos vetores: %u referencias ha 120 s: segue na referencia %u, a boa %u (com %u) continua guardada e volta quando a contagem voltar\n", t, R.ref_last_n, VC_HK(), kgood, ngood); t_low = t; }   /* (RC19) no "new count accepted": a real low scene keeps the last reference, the good one is never lost */
      if (low && g_volta && !lsv && !hold && best_k == kgood && t - t_vm <= 4) { ruim = 0; vc_ag = 0; goto vc_desc; }   /* (RC23) just after the menu: the game is still leaving its pause. A lower reference now would be used for 1-4 s of normal game, before the vectors are written there */
      if (low && g_volta && hold == 2) hold = 1;   /* (RC23) the count fell again during the 1 s test: test the good one again later (RC22 took the lower one as the result of the test) */
      if (low) { if (!hold) { hold = 1; t_low = t; fprintf(f, "t=%d copia dos vetores: so %u referencias no quadro (boa com %u): fica na referencia %u ate voltar\n", t, R.ref_last_n, ngood, VC_HK()); }
        if (VC_HK() != best_k) { best_k = VC_HK(); kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4); }
        ruim = 0; vc_ag = 0; goto vc_desc; }   /* garbage now = the mid frame without vector during the peak (vg_ext), as before */
      if (hold == 1) { hold = 2; t_h = t; best_k = kgood; kernel_proc_copyin(pid, &best_k, A + __builtin_offsetof(struct sub_area, ref_r), 4); fprintf(f, "t=%d copia dos vetores: %u referencias de novo: testando a referencia %u por 1 s\n", t, R.ref_last_n, best_k); ruim = 0; goto vc_desc; }
      if (hold == 2) { if (t - t_h < 1) goto vc_desc; hold = 0;
        if (r_now < 0.005f) fprintf(f, "t=%d copia dos vetores: referencia %u limpa de novo (%.2f%%)\n", t, best_k, r_now * 100.f);
        else { fase = 0; g_vc_carry = kgood; kmax_drop = 1; fprintf(f, "t=%d copia dos vetores: referencia %u com lixo (%.1f%%) depois da volta: nova varredura (ela primeiro)\n", t, best_k, r_now * 100.f); return; } } }
    ruim = (r_now > 0.005f || c.want != 2) ? ruim + 1 : 0;
    vc_ag = (asy && r_now > 0.005f) ? vc_ag + 1 : 0;
    if (vc_ag >= 2) { vc_async_off = 1; vc_ag = 0; ruim = 0; fprintf(f, "t=%d copia dos vetores: lixo com copia assincrona -> volta a sincrona\n", t); return; }
    if (!ruim && t - t_ok >= 60) w3 = 10;   /* back to the short wait only after 60 s clean */
    if (ruim >= 4) {   /* the copy has garbage again or stopped: XRS goes back to the game's vectors */
      if (g_ext_desc[0][0] == (uint32_t)(g_vc_dst >> 8)) { g_ext_desc[0][0] = orig[0]; g_ext_desc[0][1] = orig[1]; g_ext_desc[0][7] = orig[7]; }
      int r = lsfg_rebuild(pid, f, s); fase = g_vc_fase = 3; t3 = t; ruim = 0; if (t - t_ok < 60) w3 = w3 < 60 ? w3 * 2 : 120;   /* so that a single bad sample does not drop it again */
      fprintf(f, "t=%d copia dos vetores: com lixo de novo (%.1f%%, estado %d): XRS volta aos vetores do jogo (refeito ok=%d), nova varredura em 10 s\n", t, r_now * 100.f, c.want, r); return; }
    vc_desc:
    if (g_ext_desc[0][0] != (uint32_t)(g_vc_dst >> 8) && g_ext_addr[0] == g_vc_src && (!g_vc_t || t - (int)g_vc_t >= 5)) {
      g_vc_t = (uint64_t)t; memcpy(orig, g_ext_desc[0], sizeof orig); memcpy(g_vc_orig, g_ext_desc[0], sizeof g_vc_orig); g_vc_have = 1;
      g_ext_desc[0][0] = (uint32_t)(g_vc_dst >> 8); g_ext_desc[0][1] = (g_ext_desc[0][1] & ~0xffu) | (uint32_t)((g_vc_dst >> 40) & 0xff);
      g_ext_desc[0][7] = (g_ext_desc[0][7] & ~0x00ffffffu) | (uint32_t)((g_vc_mdst >> 16) & 0x00ffffffu);
      if (g_rebuild_n != rb_ok) { int r = lsfg_rebuild(pid, f, s); rb_ok = g_rebuild_n; fprintf(f, "t=%d copia dos vetores: descritor reaplicado (ok=%d)\n", t, r); }   /* the scan only rewrote the variable: the lists on the GPU already point at the copy */
      }
    static int t_l = 0; if (t - t_l >= 10) { t_l = t; fprintf(f, "t=%d copia dos vetores: referencia %u, lixo agora %.2f%%, %lu copias\n", t, best_k, r_now * 100.f, c.cp_n); }
  }
  if (lsv || sy) g_lsv_hold = hold || r_now >= 0.005f;   /* (RC21e) fewer references than usual, or garbage now (the XRS rule, 0.5%): Guard without vectors until it is over */
  if (fase == 3 && firme) {   /* (RC18) on the game's vectors: a sweep needs 4 bad seconds in a row; every w3 with the count normal the saved reference is checked 1 s */
    ruim3 = r_now >= 0.005f ? ruim3 + 1 : 0;
    if (vmenu) { }   /* (RC19) menu open: wait */
    else if (kgood && R.ref_last_n < ngood) { fase = 0; from3 = 0; fprintf(f, "t=%d copia dos vetores: so %u referencias (boa com %u) nos vetores do jogo: de volta a copia\n", t, R.ref_last_n, ngood); }   /* the live vectors snow: hold on the copy */
    else if (t - t3 >= w3) {
      if (kgood) { fase = 0; g_vc_carry = kgood; from3 = 1; fprintf(f, "t=%d copia dos vetores: tentando a referencia salva %u (%u refs no quadro)\n", t, kgood, R.ref_last_n); }
      else if (ruim3 >= 4) { fase = 0; fprintf(f, "t=%d copia dos vetores: nova varredura (vetores do jogo com %.1f%% de lixo ha %d s)\n", t, r_now * 100.f, ruim3); } } }
  else if (fase == 3 && t - t3 >= w3 && r_now >= 0.005f) { /* only with garbage in the game's vectors: sweep again */
    fase = 0; fprintf(f, "t=%d copia dos vetores: nova varredura (vetores do jogo com %.1f%% de lixo)\n", t, r_now * 100.f); }
}
/* (RC4) live check of the phone fix (boot3 ui_fone), read-only, native 1080p/1440p only: for each fixed UI root (lea rdi at
 * 0x359ac4b and 0x359ad40..0x359aecd, element = target + 0x18) the own-screen pointer [+0x1f0] (1 = set) and the scale float at
 * +0x108. One line every 5 s, only when something changed. */
static void ui_roots_tick(pid_t pid, FILE *f, int t) {
  static const uint32_t R[15] = {0xaf95598, 0xaf96958, 0xaf97cc8, 0xaf99038, 0xaf9a3a8, 0xaf9b718, 0xaf9ca88, 0xaf9ddf8,
                                 0xaf9f168, 0xafa04d8, 0xafa1848, 0xafa2bb8, 0xafa3f28, 0xafa5298, 0xafa6608};
  static char prev[400]; static int t_last = -100;
  if (t - t_last < 5) return; t_last = t;
  char line[400]; int n = 0; line[0] = 0;
  for (int i = 0; i < 15 && n < (int)sizeof line - 24; i++) { uint64_t scr = 0; float sc = -1.0f;
    if (kernel_proc_copyout(pid, BASE + R[i] + 0x1f0, &scr, 8) || kernel_proc_copyout(pid, BASE + R[i] + 0x108, &sc, 4)) n += snprintf(line + n, sizeof line - n, " %d:?", i);
    else n += snprintf(line + n, sizeof line - n, " %d:%d/%.3g", i, scr ? 1 : 0, sc); }
  if (strcmp(line, prev)) { memcpy(prev, line, sizeof prev); fprintf(f, "t=%d raizes UI (tela propria/escala):%s\n", t, line); }
}
/* Capture (diagnostic): on the next frame the capture section runs; then the crops are copied to files. */
static int g_cap_n;
static int cap_once(pid_t pid, FILE *f, struct mh_state *s, const char *pre, int quiet) {
  if (s->pipe_kind < 1 || s->pipe_kind > LP_NPIPES || !LP_PIPES[s->pipe_kind - 1]->cap_img[0]) {
    fprintf(f, "captura: so nos modos com captura\n"); notify("LPZ: capture needs a Guard mode"); return 0;
  }
  const struct lp_pipe *lp = LP_PIPES[s->pipe_kind - 1];
  if (g_lite_on && g_lp == &EXB) { fprintf(f, "captura: recusada com o XRS Lite ligado (as imagens da captura guardam o Lite)\n"); if (!quiet) notify("LPZ: capture is off while XRS Lite is on"); return 0; }   /* (TEST81-LITE) */
  if (!g_ext_addr[0] && !g_ext_addr[1]) {
    notify("LPZ: looking for game motion vectors...");
    if (ext_scan(pid, f)) lsfg_rebuild(pid, f, s);
  }
  uint32_t before = s->cap_done, one = 1, now = before;
  /* (TEST81) XRS: the icon pass writes the capture images from the mid frame while EXT[107] bit 1 is set */
  int cei = -1; uint32_t cic = IC_WORD();
  if (lp == &EXB && g_lp == &EXB && g_ic_ok) { for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) cei = (int)i;
    if (cei >= 0) { uint32_t v = cic | 2u; kernel_proc_copyin(pid, &v, lp_img_addr(cei) + 107 * 4, 4); } }
  kernel_proc_copyin(pid, &one, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, cap_req), 4);
  for (int i = 0; i < 60 && now == before; i++) { usleep(50000); kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, cap_done), &now, 4); }
  if (now == before) { if (cei >= 0) kernel_proc_copyin(pid, &cic, lp_img_addr(cei) + 107 * 4, 4); fprintf(f, "captura: o quadro nao rodou\n"); return 0; }
  usleep(quiet ? 60000 : 200000);
  if (cei >= 0) { kernel_proc_copyin(pid, &cic, lp_img_addr(cei) + 107 * 4, 4); usleep(60000);   /* stop: the last mid frame stays whole in 15..21 */
    if (!quiet) fprintf(f, "captura: imagens do quadro do meio (passe dos icones)\n"); }
  static const char *nome0[8] = {"anterior", "atual", "gerado", "vetores", "profundidade", "x", "x", "x"};
  static const char *nome2[8] = {"anterior", "atual", "gerado", "cand0", "cand1", "cand2", "cand3", "x"};
  static const char *nome3[8] = {"anterior", "atual", "gerado", "gerado_zoom", "profundidade", "vetores", "x", "x"};
  static const char *nome1[8] = {"anterior", "atual", "vetores", "profundidade", "prof_anterior", "x", "x", "x"};
  static const char *nome5[8] = {"gerado", "zoom_gerado", "zoom_atual", "legenda_gerado", "hud", "profundidade", "x", "x"};
  static const char *nome6[8] = {"cor_n", "cor_n1", "gerado", "vetores_n1", "prof_n1", "prof_n_meia", "hud", "x"};   /* XRS (TEST81: names = what each image holds, like nome8;
   * before: previsto = N, zoom_previsto = N+1, zoom_atual = generated, hud = raw vectors, vetores = half depth of N, x = HUD) */
#ifdef LPZ_CAPFULL
  static const char *nome8[8] = {"cor_n", "cor_n1", "gerado", "vetores_n1", "prof_n1", "prof_n_meia", "hud", "x"};   /* XRS Sync, full screen */
  const char *const *nome = (lp == &EXB || lp == &EXL) ? nome8 :
#else
  const char *const *nome = (lp == &EXB || lp == &EXL) ? nome6 :
#endif
  IS_LPCAP(lp) ? nome1 : (IS_MG(lp) || lp == &LG50) ? nome5 : (lp == &VGP || lp == &LH50) ? nome2 : nome0;
  size_t bmax = 2304 * 1296 * 4;   /* or the pipe's largest capture */
  for (int j = 0; j < 8; j++) if (lp->cap_img[j]) { size_t n = (size_t)lp->images[lp->cap_img[j]].w * lp->images[lp->cap_img[j]].h * 4; if (n > bmax) bmax = n; }
  uint8_t *b = malloc(bmax); if (!b) return 0;
  for (int j = 0; j < 8; j++) {
    if (!lp->cap_img[j]) continue;
    uint64_t a = s->va + lp->off_images + lp->images[lp->cap_img[j]].off;
    uint32_t cw = lp->images[lp->cap_img[j]].w, ch = lp->images[lp->cap_img[j]].h; size_t len = (size_t)cw * ch * 4;
    char path[96]; snprintf(path, sizeof path, "%s%s.rgba", pre, nome[j]);
    int rc = kernel_proc_copyout(pid, a, b, len);
    FILE *o = rc ? NULL : fopen(path, "wb"); if (o) { fwrite(b, 1, len, o); fclose(o); }
    if (!quiet || rc) fprintf(f, "captura: %s %ux%u rc=%d\n", path, cw, ch, rc);
  }
  free(b);
  return 1;
}
/* (TEST81) Bench capture (/data/lpz/capturar_bancada, optional content = cycles 1..3, default 3; XRS with the combo OFF).
 * The cb_bc pass (last of the mid list) writes K consecutive cycles - N, N+1, the generated frame G shown between them, the game's
 * HUD with alpha, its vectors and depth of N+1, the XRS EXT words - LINEAR into 3 free areas of the pipe; the GPU closes each
 * slot (EXT[109]) and stops after K, so nothing changes while the CPU reads. Files: /data/lpz/bc<N>_<cycle>_*.raw + bc<N>.txt. */
static int g_bc_n;
static void bench_capture(pid_t pid, FILE *f, struct mh_state *s, int K) {
  if (K < 1 || K > 3) K = 3;
  if (g_lite_on && g_lp == &EXB) { fprintf(f, "bancada: recusada com o XRS Lite ligado (as areas da bancada guardam o Lite)\n"); notify("LPZ: bench capture is off while XRS Lite is on"); return; }   /* (TEST81-LITE) */
  if (s->stage != 5 || g_lp != &EXB || !g_bc_ok) { fprintf(f, "bancada: recusada (%s)\n", g_lp == &EXL ? "so com o combo desligado" : !g_bc_ok ? g_bc_why : "XRS nao esta gerando");
    notify("LPZ: bench capture needs XRS running with the combo off"); return; }
  int ei = -1; for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) ei = (int)i; if (g_lp == &EXL && g_cb_var >= 2) ei = hud_ext_img();   /* (RC14) sync: EX's EXT (6), never the Guard's own (31) */
  if (ei < 0) return;
  uint64_t ea = lp_img_addr(ei);
  uint32_t ic = IC_WORD(), cx = (uint32_t)tune_num("bc_x", 1920.0f), cy = (uint32_t)tune_num("bc_y", 1080.0f);
  uint32_t z = 0, kk = (uint32_t)K, c = (cx & 0xffffu) | (cy << 16), on = ic | 4u, done = 0;
  kernel_proc_copyin(pid, &z, ea + 109 * 4, 4); kernel_proc_copyin(pid, &z, ea + 110 * 4, 4);
  kernel_proc_copyin(pid, &kk, ea + 108 * 4, 4); kernel_proc_copyin(pid, &c, ea + 111 * 4, 4); kernel_proc_copyin(pid, &on, ea + 107 * 4, 4);
  for (int i = 0; i < 300 && done < kk; i++) { usleep(10000); kernel_proc_copyout(pid, ea + 109 * 4, &done, 4); }
  kernel_proc_copyin(pid, &ic, ea + 107 * 4, 4);
  if (done < kk) { fprintf(f, "bancada: so %u de %d ciclos em 3 s (o XRS gerou?)\n", done, K); if (!done) { notify("LPZ: bench capture failed"); return; } }
  int N = ++g_bc_n; char path[96]; snprintf(path, sizeof path, "/data/lpz/bc%d.txt", N); FILE *tx = fopen(path, "w");
  uint8_t *b = malloc(1 << 20); if (!b) { if (tx) fclose(tx); return; }
  static const char *nm[7] = {"cor_n", "cor_n1", "gerado", "hud", "vetores", "prof", "ext"};
  if (tx) fprintf(tx, "LPZ bancada %d (%s): %u ciclos seguidos (ciclo 0 = mais antigo; o N+1 de um e o N do proximo). Tudo LINEAR, sem tiling, little endian.\n"
                      "cor_n/cor_n1/gerado/hud: recorte do 4K, RGBA8 (byte 0 = R; hud com o alfa da camada do jogo em A); gerado = quadro do XRS mostrado entre N e N+1\n"
                      "vetores: RG16F cru (2 half: x, y em px do jogo; N+1 em p -> N em p + v) do N+1; prof: R32F cru (Z invertido) do N+1; ext: 1024 uint do XRS (0/1 = tamanho do jogo)\n", N, LPZ_VERSION, done);
  fprintf(f, "bancada %d: %u ciclos (combo desligado, recorte em %u,%u):\n", N, done, cx, cy);
  for (uint32_t sl = 0; sl < done; sl++) {
    uint64_t base = lp_img_addr(g_bc_img0 + (int)sl); uint32_t H[16];
    if (kernel_proc_copyout(pid, base, H, sizeof H) || H[0] != 0x425A504Cu) { fprintf(f, "  ciclo %u: cabecalho invalido\n", sl); continue; }
    uint32_t w = H[5], h = H[6], nw = H[9], nh = H[10];
    uint64_t off[7] = {H[13], H[13] + (uint64_t)w * h * 4, H[13] + 2ULL * w * h * 4, H[13] + 3ULL * w * h * 4, H[14], H[15], 256};
    uint64_t len[7] = {(uint64_t)w * h * 4, (uint64_t)w * h * 4, (uint64_t)w * h * 4, (uint64_t)w * h * 4, (uint64_t)nw * nh * 4, (uint64_t)nw * nh * 4, 4096};
    for (int j = 0; j < 7; j++) { snprintf(path, sizeof path, "/data/lpz/bc%d_%u_%s.raw", N, sl, nm[j]); FILE *o = fopen(path, "wb"); int rc = !o;
      for (uint64_t q = 0; o && q < len[j] && !rc; q += 1 << 20) { size_t m = len[j] - q > (1 << 20) ? (1 << 20) : (size_t)(len[j] - q); rc = kernel_proc_copyout(pid, base + off[j] + q, b, m); if (!rc) fwrite(b, 1, m, o); }
      if (o) fclose(o);
      fprintf(f, "  %s %s rc=%d\n", path, j < 4 ? "RGBA8" : j == 4 ? "RG16F" : j == 5 ? "R32F" : "uint32", rc); }
    char ln[256]; snprintf(ln, sizeof ln, "ciclo %u: cor %ux%u em x=%u y=%u do 4K | vetores/prof %ux%u em x=%u y=%u da resolucao do jogo (textura de vetores %ux%u, profundidade %ux%u)\n",
                           sl, w, h, H[3], H[4], nw, nh, H[7], H[8], H[11] & 0xffffu, H[11] >> 16, H[12] & 0xffffu, H[12] >> 16);
    fputs(ln, f); if (tx) fputs(ln, tx); }
  free(b); if (tx) fclose(tx);
  notify("LPZ: bench frames captured");
}
#include "taa_hook.h"   /* (TEST93-TAA) medicao do upscaler do jogo: gancho de passagem + captura propria (chave taa_cap, padrao 0) */
static void capture(pid_t pid, FILE *f, struct mh_state *s) {
  if (g_lp == &EXL && g_cb_var < 2 && s->stage == 5) { if (cb_capture(pid, f)) notify("LPZ: frames captured"); return; }   /* (TEST79) combo: its own capture */
  char pre[64]; snprintf(pre, sizeof pre, "/data/lpz/cap%d_", ++g_cap_n);
  if (cap_once(pid, f, s, pre, 0)) notify("LPZ: frames captured");
}
#ifdef LPZ_LATENCY_TEST
/* Live tuning. /data/lpz/tune.txt: "key value" lines -> EXTB float words plus the marker 0x4C505A31 at
 * word 40 (no file: marker 0 = shader defaults). Re-sent every 2 s (the pipe may be rebuilt).
 * /data/lpz/auto_analogico (test builds): "value reads" lines (up to 32; right stick X 0..255) in a loop. */
/* Pause-menu diagnostic, read-only; off without /data/lpz/diag_pausa_on. Reads the sorted screen vector of
 * the UI manager (16-byte entries {u32 id, pad, ptr obj}), finds pause_menu (joaat 0x01c46ad2) and writes:
 *   diag_telas.txt = list of {id, ptr} (rewritten on change)
 *   diag_pausa_N.bin = 4 KB of the object + 4 KB of each first-level heap pointer (at most 48), up to 3 files.
 * Every read happens only if vm_covers confirms the range is mapped. */
static void diag_pausa(pid_t pid, FILE *f, int t) {
  static int nfile = 0, last_t = -100, have = 0; static uint64_t pobj = 0, plist = 0; static uint8_t prev[4096];
  if (nfile >= 3 || !dev_on("/data/lpz/diag_pausa_on")) return;
  const uint64_t G = BASE + 0xe76f518ULL;
  static int why_prev = -1; int why = 0;
#define DIAG_WHY(n) do { why = (n); if (why != why_prev) { fprintf(f, "t=%d diag pausa: parou no passo %d (G=%#lx vp=%#lx cnt=%u)\n", t, why, G, vp, cnt); why_prev = why; } return; } while (0)
  uint64_t vp = 0; uint16_t cnt = 0;
  { int vc = vm_covers(pid, G, 0x30); if (vc != 1) DIAG_WHY(10 + vc); }
  /* Scan G-0x100..G+0x100 for the first heap atArray {T*, u16 n, u16 cap} with 0<n<=cap<256 that holds the pause_menu id. */
  { static uint8_t gb[0x200]; static uint8_t ev[256 * 16]; uint64_t hit = 0;
    if (!kernel_proc_copyout(pid, G - 0x100, gb, sizeof gb)) for (int o = 0; o + 12 <= (int)sizeof gb && !hit; o += 8) {
      uint64_t pp; uint16_t n2, c2; memcpy(&pp, gb + o, 8); memcpy(&n2, gb + o + 8, 2); memcpy(&c2, gb + o + 10, 2);
      if (pp < 0x1000000000ULL || pp >= 0x2000000000ULL || !n2 || n2 > c2 || c2 >= 256) continue;
      if (vm_covers(pid, pp, (uint64_t)n2 * 16) != 1 || kernel_proc_copyout(pid, pp, ev, (size_t)n2 * 16)) continue;
      for (int i = 0; i < n2; i++) { uint32_t id; memcpy(&id, ev + i * 16, 4); if (id == 0x01c46ad2) { hit = G - 0x100 + o; break; } } }
    static uint64_t hit_prev = 1; if (hit != hit_prev) { fprintf(f, "t=%d diag pausa: varredura atArray -> %#lx\n", t, hit); hit_prev = hit; }
    if (hit) { kernel_proc_copyout(pid, hit, &vp, 8); kernel_proc_copyout(pid, hit + 8, &cnt, 2); goto vetor_ok; } }
  /* the game does rcx = *(G) and reads [rcx+0x20]/[rcx+0x28]: G holds a pointer to the manager */
  { uint64_t mg = 0;
    if (!kernel_proc_copyout(pid, G, &mg, 8) && mg && vm_covers(pid, mg, 0x30) == 1 &&
        !kernel_proc_copyout(pid, mg + 0x20, &vp, 8) && !kernel_proc_copyout(pid, mg + 0x28, &cnt, 2) && vp && cnt && cnt < 256) {
      static uint64_t mg_prev = 0; if (mg != mg_prev) { fprintf(f, "t=%d diag pausa: gerenciador *G = %#lx (vetor %#lx, %u)\n", t, mg, vp, cnt); mg_prev = mg; }
      goto vetor_ok; }
    vp = 0; cnt = 0; }
  if (kernel_proc_copyout(pid, G + 0x20, &vp, 8) || kernel_proc_copyout(pid, G + 0x28, &cnt, 2)) DIAG_WHY(2);
vetor_ok:
  if (!vp || !cnt || cnt >= 256) {   /* wrong address/format: save 0x200 bytes around the global, once */
    static int raw = 0; if (!raw) { uint8_t gb[0x200]; if (!kernel_proc_copyout(pid, G - 0x100, gb, sizeof gb)) { FILE *q = fopen("/data/lpz/diag_pausa_G.bin", "wb");
      if (q) { fwrite(gb, 1, sizeof gb, q); fclose(q); raw = 1; fprintf(f, "t=%d diag pausa: diag_pausa_G.bin (G-0x100 .. G+0x100)\n", t); } } }
    DIAG_WHY(3); }
  if (vm_covers(pid, vp, (uint64_t)cnt * 16) != 1) DIAG_WHY(4);
  static uint8_t ent[256 * 16];
  if (kernel_proc_copyout(pid, vp, ent, (size_t)cnt * 16)) DIAG_WHY(5);
  uint64_t obj = 0, sig = vp ^ ((uint64_t)cnt << 48);
  for (int i = 0; i < cnt; i++) { uint32_t id; uint64_t op; memcpy(&id, ent + i * 16, 4); memcpy(&op, ent + i * 16 + 8, 8); sig = sig * 31 + id + op; if (id == 0x01c46ad2u) obj = op; }
  if (sig != plist) { FILE *q = fopen("/data/lpz/diag_telas.txt", "w");
    if (q) { fprintf(q, "t=%d vetor=%#lx contagem=%u\n", t, vp, cnt);
      for (int i = 0; i < cnt; i++) { uint32_t id; uint64_t op; memcpy(&id, ent + i * 16, 4); memcpy(&op, ent + i * 16 + 8, 8); fprintf(q, "%08x %#lx%s\n", id, op, id == 0x01c46ad2u ? " pause_menu" : ""); }
      fclose(q); }
    plist = sig; }
  if (!obj) DIAG_WHY(6);
  if (vm_covers(pid, obj, 4096) != 1) DIAG_WHY(7);
  static uint8_t cur[4096];
  if (kernel_proc_copyout(pid, obj, cur, sizeof cur)) DIAG_WHY(8);
  if (why_prev != 0) { fprintf(f, "t=%d diag pausa: lendo pause_menu obj %#lx (vetor %#lx, %u telas)\n", t, obj, vp, cnt); why_prev = 0; }
  int nd = 0; if (have && obj == pobj) for (int i = 0; i < 4096; i++) nd += cur[i] != prev[i];
  int dump = !have || obj != pobj ? (nfile == 0) : (nd >= 4 && t - last_t >= 10);
  memcpy(prev, cur, sizeof prev); pobj = obj; have = 1;
  if (!dump) return;
  char fn[64]; snprintf(fn, sizeof fn, "/data/lpz/diag_pausa_%d.bin", nfile);
  FILE *q = fopen(fn, "wb"); if (!q) return;
  uint64_t hd[4] = {0x4C505A5041555345ULL, obj, (uint64_t)t, (uint64_t)nd}; fwrite(hd, 8, 4, q); fwrite(cur, 1, 4096, q);
  static uint8_t sub[4096]; uint64_t seen[48]; int ns = 0;
  for (int o = 0; o + 8 <= 4096 && ns < 48; o += 8) { uint64_t a; memcpy(&a, cur + o, 8);
    if (a < 0x100000000ULL || a >= 0x10000000000ULL || (a & 7)) continue;
    int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == a; if (dup) continue;
    if (vm_covers(pid, a, 4096) != 1 || kernel_proc_copyout(pid, a, sub, sizeof sub)) continue;
    seen[ns++] = a; uint64_t sh[2] = {(uint64_t)o, a}; fwrite(sh, 8, 2, q); fwrite(sub, 1, 4096, q); }
  fclose(q);
  fprintf(f, "t=%d diag pausa: %s (obj %#lx, %d bytes mudaram, %d ponteiros)\n", t, fn, obj, nd, ns);
  nfile++; last_t = t;
}
static void tune_tick(pid_t pid, FILE *f, struct mh_state *s, int t) {
  static const char *K[16] = {"desconto", "zoom", "zona", "ganho", "preench", "borrao", "memoria", "debug", "desfoque", "memvet", "nucleo", "suave", "detalhe", "ftela", "guarda", "rampa"};
  static uint32_t prev[17]; static int have_prev;
  uint32_t w[17] = {0}; float v[16] = {0, 0.03f, 0.15f, 1.0f, 0, 10.0f, 1.0f, 0, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.22f};   /* defaults */
  FILE *tf = fopen("/data/lpz/tune.txt", "r");
  uint32_t fovm = 15; float cbk = 0, fovp = 0, gen = 0, vert = 0, sol = 1, flx2 = 1, corte = 1, acel = 0.5f, escala = 0.8f, parada = 1, trava = 1, camjogo = 0, fundo = 0, fundok = 0.6f, longe = 0, camada = 0, cartao = 1; /* tune keys: camada (EXT 100), exact game camera in low latency (EXT 58), predicted ramp (EXT 52/53), "fov" (percent, 106 = 6% wider: game field of view via boot3 + matching zoom) */
  if (g_native || lp_out_small()) {   /* (RC6) native 1080p/1440p: options that only work at 4K are ignored even if tune.txt has them (one log line each) */
    static const char *NK[6] = {"corte", "fluxo", "fluxo2", "contraluz", "combo", "lite"}; static int told;
    float *NV[5] = {&corte, &gen, &flx2, &sol, &cbk};
    for (int i = 0; i < 6; i++) { int on = i < 5 ? *NV[i] >= 0.5f : tune_num("lite", 0.0f) >= 0.5f;
      if (on && !(told & (1 << i))) { told |= 1 << i; fprintf(f, "t=%d nativo: %s so em 4K, ignorada\n", t, NK[i]); }
      if (i < 5) *NV[i] = 0; } }
  { static uint32_t lv_prev = 99; uint32_t lv = 0;   /* no key = full */ FILE *lf = fopen("/data/lpz/tune.txt", "r"); if (lf) { char k2[32]; float x2; while (fscanf(lf, "%31s %f", k2, &x2) == 2) if (!strcmp(k2, "leve")) lv = (uint32_t)x2; fclose(lf); }
    g_leve = lv; if (lv != lv_prev) { fprintf(f, "t=%d XRS leve: %u (%s)\n", t, lv, lv & 1u ? "sem sombra piscando e sem vetor do carro" : "completo"); lv_prev = lv; ui_push(pid); } }
  if (tf) { char k[32]; float x; while (fscanf(tf, "%31s %f", k, &x) == 2) { if (!strcmp(k, "fov")) fovp = x; if (!strcmp(k, "ampliar")) vert = x; if (!strcmp(k, "fluxo")) gen = x; if (!strcmp(k, "combo")) cbk = x; if (!strcmp(k, "contraluz")) sol = x; if (!strcmp(k, "fluxo2")) flx2 = x; if (!strcmp(k, "corte")) corte = x; if (!strcmp(k, "camada")) camada = x; if (!strcmp(k, "fovmask")) fovm = (uint32_t)x; if (!strcmp(k, "vertical")) vert = x; if (!strcmp(k, "acel")) acel = x; if (!strcmp(k, "escala")) escala = x; if (!strcmp(k, "parada")) parada = x; if (!strcmp(k, "trava")) trava = x; if (!strcmp(k, "camjogo")) camjogo = x; if (!strcmp(k, "fundo")) fundo = x; if (!strcmp(k, "fundok")) fundok = x; if (!strcmp(k, "longe")) longe = x; if (!strcmp(k, "cartao")) cartao = x; if (!strcmp(k, "sync")) g_sync_md = x; if (!strcmp(k, "syncbud")) g_sync_bud = x; if (!strcmp(k, "synctol")) g_sync_tol = x; if (!strcmp(k, "syncmix")) g_sync_mix = x; if (!strcmp(k, "syncdil")) g_sync_dil = x; if (!strcmp(k, "shutter")) g_shut_ang = x; if (!strcmp(k, "shutcap")) g_shut_cap = x; if (!strcmp(k, "syncguard")) g_sync_guard = x; if (!strcmp(k, "adianta")) g_adianta = x;   /* EXT 48 = fluxo, 49 = ampliar, 50 = contraluz, 51 = fluxo2, 57 = corte */ for (int i = 0; i < 16; i++) if (!strcmp(k, K[i])) v[i] = x; } fclose(tf);
  { static float ad_prev = -1, au_prev = -1; float au = tune_num("adianta_auto", 1.0f);   /* (RC21b) proof of the effective Frame pacing (default Steady 4 + auto) */
    if (g_adianta != ad_prev || au != au_prev) { fprintf(f, "t=%d frame pacing: adianta %.0f ms (%s), auto %s\n", t, g_adianta, g_adianta > 0 ? "Steady" : "Off", au >= 0.5f ? "ligado" : "desligado"); ad_prev = g_adianta; au_prev = au; } }
    if (fovp > 100.5f && fovp < 150.0f) v[1] = fovp / 100.0f - 1.0f;   /* zoom = k - 1: normal framing */
    for (int i = 0; i < 8; i++) memcpy(&w[i], &v[i], 4); for (int i = 8; i < 16; i++) memcpy(&w[i + 1], &v[i], 4); w[8] = 0x4C505A31u; }
  int ei = -1;
  if (g_lp) for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) ei = (int)i; if (g_lp == &EXL && g_cb_var >= 2) ei = hud_ext_img();   /* (RC14) sync: EX's EXT (6), never the Guard's own (31) */
  { static float fov_prev = -1; static uint32_t fovm_prev = 99; float kf = (fovp > 100.5f && fovp < 150.0f) ? fovp / 100.0f : 0.0f;   /* 0 = off */
    if (g_fov_at && s->stage == 5 && (kf != fov_prev || fovm != fovm_prev || t % 2 == 0)) { kernel_proc_copyin(pid, &kf, g_fov_at + FOV_K_OFF, 4); kernel_proc_copyin(pid, &fovm, g_fov_at + FOV_M_OFF, 4);   /* CAVE_STATE + 0x40 (boot3/mkfov.py) */
      if (kf != fov_prev || fovm != fovm_prev) { fprintf(f, "t=%d fov: k=%.3f (zoom %.3f) mascara=%u\n", t, kf, v[1], fovm); fov_prev = kf; fovm_prev = fovm; } } }
#ifdef LPZ_CAM   /* test only: the camera state lives in the VI-Patch area */
  /* Camera lead (boot3/cam.c, state at 0xEBC6D00): keys cam (mode 0 measure / 1 turn after / 2 turn before),
   * camlead, camd, caml, camsign, camra, camk, camdelay, cammax, camganho; camlog 1 = stick x turn ring to cam_anel.txt */
  if (s->stage == 5) {
    float cp[12] = {0, 2.0f, 0, 0.0f, 1.0f, 0.22f, 0, 0, 0.25f, 0, 0, 1.0f};   /* [2] camkv (0 = vertical off), [3] campf, [4] campu */ uint32_t mg = 0x43414D31u; int clog = 0;
    static const char *CK[12] = {"cam", "camlead", "camkv", "camlim", "campu", "camra", "camk", "", "cammax", "", "camdelay", "camganho"};
    FILE *cf = fopen("/data/lpz/tune.txt", "r");
    int has_cam = 0, csite = -1, cglob = 0, ccoast = 0, csuave = 1, cext = 1; uint32_t ctest = 0;   /* without the "cam" key in tune.txt the routine stays idle (magic 0) */
    if (cf) { char k[32]; float x; while (fscanf(cf, "%31s %f", k, &x) == 2) { if (!strcmp(k, "camlog")) clog = (int)x; if (!strcmp(k, "cam")) has_cam = 1; if (!strcmp(k, "camtest")) ctest = (uint32_t)x; if (!strcmp(k, "camsite")) csite = (int)x; if (!strcmp(k, "camglob")) cglob = x >= 1; if (!strcmp(k, "camcoast")) ccoast = x >= 1; if (!strcmp(k, "camsuave")) csuave = x >= 1; if (!strcmp(k, "camext")) cext = x >= 1;
        for (int i = 0; i < 12; i++) if (CK[i][0] && !strcmp(k, CK[i])) cp[i] = x; } fclose(cf); }
    if (!has_cam) mg = 0;
    if (ei >= 0) kernel_proc_copyout(pid, lp_img_addr(ei) + 20 * 4, &cp[7], 4);   /* zp = EXTB e[20] */
    uint32_t pw[12]; memcpy(pw, cp, sizeof pw); pw[0] = (uint32_t)cp[0] | (cglob ? 0x20u : 0u) | (ccoast ? 0x40u : 0u) | (csuave ? 0u : 0x80u) | (cext ? 0u : 0x100u); pw[9] = mg; pw[10] = (uint32_t)cp[10];
    kernel_proc_copyin(pid, pw, 0xEBC6D00ULL, sizeof pw);
    kernel_proc_copyin(pid, &ctest, 0xEBC6D34ULL, 4);
    { static int mg_prev = -1, ct_prev = -1; if ((int)(mg != 0) != mg_prev || (int)ctest != ct_prev) { fprintf(f, "t=%d cam: rotina %s, teste=%u\n", t, mg ? "LIGADA" : "parada", ctest); mg_prev = mg != 0; ct_prev = (int)ctest; } }
    struct { uint32_t calls, have; float pfx, pfy, v, K, th, D; uint32_t steady, lastst, ncut, nlearn; float nearv, vprev; uint32_t ri; uint8_t sh[4]; float raw[24];
             uint32_t rsite; float dm; struct { uint8_t stk, rel, creq, fl; int16_t v, th; } ev[16]; int16_t pv[16]; uint8_t sy[16]; float pfz; uint8_t evpad[4]; } cs;
    kernel_proc_copyout(pid, 0xEBC6D40ULL, &cs, sizeof cs);
    /* Saved vertical limit: the camera learns where the game stops by itself (raw[10] up, raw[11] down, sine of
     * the pitch). On the first pass load the value saved in /data/lpz/cam_lim.txt; save whenever a new one is learned. */
    { static int ld = 0; static float sv[2];
      if (!ld && mg) { ld = 1; FILE *lf = fopen("/data/lpz/cam_lim.txt", "r"); float a2[2] = {0, 0};
        if (lf) { if (fscanf(lf, "%f %f", &a2[0], &a2[1]) != 2) a2[0] = a2[1] = 0; fclose(lf); }
        for (int i = 0; i < 2; i++) if ((i ? -a2[i] : a2[i]) > 0.59f && (i ? -a2[i] : a2[i]) < 1.0f && cs.raw[10 + i] == 0) {
          kernel_proc_copyin(pid, &a2[i], 0xEBC6D80ULL + (10 + i) * 4, 4); cs.raw[10 + i] = a2[i]; }
        sv[0] = cs.raw[10]; sv[1] = cs.raw[11];
        fprintf(f, "t=%d cam: limite vertical salvo: sobe %.3f desce %.3f\n", t, sv[0], sv[1]); }
      if (ld && (cs.raw[10] != sv[0] || cs.raw[11] != sv[1])) { sv[0] = cs.raw[10]; sv[1] = cs.raw[11];
        FILE *lf = fopen("/data/lpz/cam_lim.txt", "w"); if (lf) { fprintf(lf, "%.5f %.5f\n", sv[0], sv[1]); fclose(lf); }
        fprintf(f, "t=%d cam: limite vertical aprendido: sobe %.3f desce %.3f (salvo)\n", t, sv[0], sv[1]); } }
    static float cp_prev[12]; static uint32_t calls_prev;
    if (memcmp(cp_prev, cp, sizeof cp_prev) && (cp_prev[7] = cp[7], memcmp(cp_prev, cp, sizeof cp_prev))) {
      fprintf(f, "t=%d cam: modo=%.0f lead=%.2f d=%.2f lat=%.2f sinal=%.0f rampa=%.2f k=%.4f max=%.2f atraso=%.0f ganho=%.2f\n", t, cp[0], cp[1], cp[2], cp[3], cp[4], cp[5], cp[6], cp[8], cp[10], cp[11]);
      memcpy(cp_prev, cp, sizeof cp_prev); }
    if (t % 2 == 0) {
      fprintf(f, "t=%d cam: chamadas=%u (+%u) v=%.4f K=%.4f (%u) giro=%.4f D=%.2f medido=%.2f zp=%.5f perto=%.3f cortes=%u\n", t, cs.calls, cs.calls - calls_prev, cs.v, cs.K, cs.nlearn, cs.th, cs.D, cs.dm, cp[7], cs.nearv, cs.ncut);
      fprintf(f, "t=%d cam: eventos=%u global=%d segura=%d suave=%d ext=%d\n", t, cs.lastst, cglob, ccoast, csuave, cext);
      calls_prev = cs.calls; }
    if (t % 10 == 1) fprintf(f, "t=%d cam: quadro dir %.3f %.3f %.3f | frente %.3f %.3f %.3f | cima %.3f %.3f %.3f | pos %.1f %.1f %.1f | fov %.2f %.3f\n", t,
      cs.raw[0], cs.raw[1], cs.raw[2], cs.raw[4], cs.raw[5], cs.raw[6], cs.raw[8], cs.raw[9], cs.raw[10], cs.raw[12], cs.raw[13], cs.raw[14], cs.raw[20], cs.raw[21]);
    { /* /data/lpz/cam_dump (N) -> N copies (1 per second) of the camera object (director) and its target */
      static int left = -1, k = 0; uint64_t dirp = 0; kernel_proc_copyout(pid, 0xEBC6D38ULL, &dirp, 8);
      if (left < 0) { FILE *df = dev_open("/data/lpz/cam_dump"); if (df) { if (fscanf(df, "%d", &left) != 1) left = 8; fclose(df); remove("/data/lpz/cam_dump"); mkdir("/data/lpz/camdump", 0777); k = 0; } }
      if (left > 0 && dirp > 0x10000) {
        static uint8_t buf[0x2000]; uint64_t base = dirp - 0x740, tgt = 0; char fn[64];
        int r1 = kernel_proc_copyout(pid, base, buf, sizeof buf);
        snprintf(fn, sizeof fn, "/data/lpz/camdump/d%d.bin", k); FILE *o = fopen(fn, "wb"); if (o) { fwrite(cs.raw, 4, 24, o); fwrite(buf, 1, sizeof buf, o); fclose(o); }
        memcpy(&tgt, buf + 0x870, 8); int r2 = -1;
        if (tgt > 0x10000) { r2 = kernel_proc_copyout(pid, tgt, buf, 0x1000); snprintf(fn, sizeof fn, "/data/lpz/camdump/e%d.bin", k); o = fopen(fn, "wb"); if (o) { fwrite(buf, 1, 0x1000, o); fclose(o); } }
        fprintf(f, "t=%d cam: copia %d diretor=%#lx rc=%d alvo=%#lx rc=%d frente %.3f %.3f\n", t, k, base, r1, tgt, r2, cs.raw[4], cs.raw[5]);
        k++; if (--left == 0) left = -1; }
    }
    { uint32_t rs = 0; (void)csite; kernel_proc_copyin(pid, &rs, 0xEBC6DE0ULL, 4); }   /* camsite N = turn recording [N] */
    (void)clog;
    if (cs.nlearn == 1) {   /* frozen ring: write the 16 frames (oldest first) and release */
      FILE *ef = fopen("/data/lpz/cam_evento.txt", "a");
      if (ef) { fprintf(ef, "t=%d evento %u (distbaixo seno_pitch_x100 - distalto altura_mm thv | sy pv; dist mm = distbaixo + 256*distalto):\n", t, cs.lastst);
        for (int j = 0; j < 16; j++) { int q = (cs.ri + j) & 15; fprintf(ef, "  %3d %4d %d %d %6d %6d | %3d %6d\n", cs.ev[q].stk, (int8_t)cs.ev[q].rel, cs.ev[q].creq, cs.ev[q].fl, cs.ev[q].v, cs.ev[q].th, cs.sy[q], cs.pv[q]); }
#ifdef LPZ_AUTO_TEST
        { uint8_t pr[16][2], pi = 0;   /* the last 16 pad reads (blob) */
          kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_rl) + 32, pr, 32);
          kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_left), &pi, 1);
          fprintf(ef, "  leituras (Ycru Yestado thv!=0 quadro%%32), quadro da camera agora=%u:\n", cs.calls & 31);
          for (int j = 0; j < 16; j++) { int q = (pi + j) & 15; fprintf(ef, "    %3d %d %d %2d\n", pr[q][0], pr[q][1] & 3, (pr[q][1] >> 2) & 1, pr[q][1] >> 3); } }
#endif
        fclose(ef); }
      uint32_t z = 0; kernel_proc_copyin(pid, &z, 0xEBC6D6CULL, 4); }
  }
#endif
  { int cw = (fx_combo(gen) && !drv_lossless()) || cbk >= 0.5f;
    { int vw = fx_cbvar(gen); if (vw != g_cb_var_want) { g_cb_var_want = vw; fprintf(f, "t=%d combo: gerador pedido %s%s\n", t, cb_var_name(vw), g_combo_act && g_cb_var != vw ? " (desliga, monta de novo e liga)" : ""); } }
    { static int gt = -1; int gw = cb_guard_tune(); if (gw != gt) { if (gt >= 0) fprintf(f, "t=%d combo_guard=%d%s\n", t, gw, g_combo_act ? " (desliga, monta de novo e liga)" : ""); gt = gw; } }
    if (g_combo_act && cb_other()) cw = 0;   /* (RC12) generator or Guard changed live: off first; the next switch on builds the other one */
    if (!g_combo_act && cb_other()) { g_combo_built = 0; g_combo_ok = 1; }   /* rebuilt by the switch on (lsfg upload) */   /* (RC11) "fluxo 9" = the combo again (open-built and live, the same EXL); the engine switch only with tune motor_veic 1 */   /* (RC10) "fluxo 9" = Lossless + Guard while driving (want_kind), not the combo; the combo only with tune "combo 1" */   /* combo: "fluxo 9" (menu: Optical flow = Lossless) or "combo 1"; the FSR flow (EXT 48) stays off */
    if (cw != g_combo_want) { g_combo_want = cw; fprintf(f, "t=%d combo: pedido %s%s%s\n", t, cw ? "LIGAR (fluxo = Lossless)" : "desligar", cw && !g_combo_ok && g_combo_built ? " - recusado: " : "", cw && !g_combo_ok && g_combo_built ? g_combo_why : ""); } }
  { static int pend_told = -1; int pd = fx_pending(gen); if (pd != pend_told) { pend_told = pd; if (pd) fprintf(f, "t=%d fluxo %.0f: aplica depois de carregar (a classe do fluxo nao troca ao vivo; continua %.0f)\n", t, gen, fluxo_eff(gen)); } }
  gen = fluxo_eff(gen); g_fsr_full = 0;   /* (RC12) FSR dropped */
  { /* (RC20) the optical flow chain (fsr_of_*, rg_fsh/rg_sol) is out of the build (its kernels are a bare s_endpgm): the FSR flow
     * classes of "fluxo" (1..8) and the keys fluxo2/contraluz/corte do nothing; one log line each if tune.txt still has them on.
     * "fluxo" 9/11/12/13 (Lossless/MihawkGen combo and sync) are engine choices, untouched (fluxo_eff already gives 0 for them). */
    static int told; float *NV[4] = {&gen, &flx2, &sol, &corte}; static const char *NK[4] = {"fluxo (FSR)", "fluxo2", "contraluz", "corte"};
    for (int i = 0; i < 4; i++) { if (*NV[i] >= 0.5f && !(told & (1 << i))) { told |= 1 << i; fprintf(f, "t=%d %s: fluxo optico fora da build (RC20), ignorada\n", t, NK[i]); } *NV[i] = 0; } }
  { static float gen_prev = -1; if (gen != gen_prev) { fprintf(f, "t=%d gerador: %.2f\n", t, gen); gen_prev = gen; } }
  { /* Mid list with only what is enabled (lsfg_build.h). Live switch in 3 steps (100 ms each): lists zeroed
 * in the game (sync_tick sends 0), wait for the GPU to let go, build and upload. */
    static int nxt, nxl, nxv, nxe, nxp, nxm;
    int sk = 1;   /* (RC20) always the LEVE list: the flow chain is out of the build */
    int le = lite_eff(); lite_refuse_note(f, t);   /* (TEST81-LITE) XRS Lite: the same 3-step switch (only the mid list changes) */
    int lv = leve2_want(le);   /* (TEST90 WP1) leve2: the same switch */
    int en = enx_want(le);   /* (RC22) enxuto: the same switch */
    int ml = ml_want(lv);   /* (RC25) meio_leve: the same switch */
    int pt = lsl_want(); if (!lsl_sync()) g_lsl_pt = pt;   /* (RC24b) other pipes: no list depends on it, no rebuild */
    /* (TEST79) a pipe switch (lsfg_upload) puts g_mid_rb back to 0 and builds the list with the current switches: a step
     * started before the switch never rewrites the list the GPU is running. The rewrite only happens while the list is
     * still unpublished (g_mid_words 0 for a whole tick: sync_tick sent 0 to the game). */
    if (!g_sync_pipe || s->stage != 5 || !g_lp) { if (g_mid_rb) busy_end(); g_mid_rb = 0; }
    else if (g_mid_rb == 0 && (sk != g_mid_skip || le != g_lite_on || lv != g_leve2 || en != g_enx || pt != g_lsl_pt || ml != g_ml) && g_mid_words[0]) { nxp = pt; nxm = ml; nxt = sk; nxl = le; nxv = lv; nxe = en; g_mid_rb = 1; g_mid_words[0] = g_mid_words[1] = 0; busy_begin(f, "APPLYING"); }
    else if (g_mid_rb == 1) { g_mid_rb = g_mid_words[0] ? 0 : 2; if (!g_mid_rb) busy_end(); }
    else if (g_mid_rb == 2 && g_mid_words[0]) { g_mid_rb = 0; busy_end(); fprintf(f, "t=%d lista do meio: troca adiada (a lista foi refeita por outra via)\n", t); }
    else if (g_mid_rb == 2) { int lc = nxl != g_lite_on, vc = nxv != g_leve2, ec = nxe != g_enx; g_mid_skip = nxt; g_lite_on = nxl; g_leve2 = nxv; g_enx = nxe; g_lsl_pt = nxp; int mc = nxm != g_ml, mr = (nxm ^ g_ml) & (ML_BLUR | ML_RBAR); g_ml = nxm;
      if (mr) { g_rb_force = 1; int r = lsfg_rebuild(pid, f, s); g_rb_force = 0; fprintf(f, "t=%d meio_leve: lista real refeita ok=%d\n", t, r); }   /* (RC25) while no mid list is published */
      if (ec) enx_note(f, t); if (lc) lt_enter(pid, f, g_lite_on); s2_write(pid, f, t, 1); lp_mid_setup(pid, f, s); g_mid_rb = 0;
      if (mc) ml_note(f, t);   /* (RC25) */
      busy_end();   /* (TEST90 WP2) s2_write: no mid list runs here */
      if (vc) leve2_note(pid, f, t);   /* (TEST90 WP1) */   /* (TEST86-LITE) lt_enter: no mid list runs now */
      if (lc) fprintf(f, "t=%d XRS Lite: %s\n", t, lite_desc(g_lite_on));
      if (lc && g_lite_on && g_lp == &EXB) lt_log_passes(f, t);   /* (TEST84-LITE) */
      fprintf(f, "t=%d lista do meio %s (fluxo %.0f fluxo2 %.0f contraluz %.0f corte %.0f)\n", t, g_mid_skip ? "LEVE: sem a cadeia do fluxo" : "completa", gen, flx2, sol, corte); }
  }
  int changed = !have_prev || memcmp(prev, w, sizeof w);
  if (ei >= 0 && s->stage == 5 && (changed || t % 2 == 0)) {
    kernel_proc_copyin(pid, w, lp_img_addr(ei) + 32 * 4, 9 * 4); kernel_proc_copyin(pid, &w[9], lp_img_addr(ei) + 43 * 4, 5 * 4); kernel_proc_copyin(pid, &w[14], lp_img_addr(ei) + 21 * 4, 3 * 4); kernel_proc_copyin(pid, &gen, lp_img_addr(ei) + 48 * 4, 4); kernel_proc_copyin(pid, &vert, lp_img_addr(ei) + 49 * 4, 4); kernel_proc_copyin(pid, &sol, lp_img_addr(ei) + 50 * 4, 4); kernel_proc_copyin(pid, &flx2, lp_img_addr(ei) + 51 * 4, 4); kernel_proc_copyin(pid, &corte, lp_img_addr(ei) + 57 * 4, 4); kernel_proc_copyin(pid, &acel, lp_img_addr(ei) + 52 * 4, 4); kernel_proc_copyin(pid, &escala, lp_img_addr(ei) + 53 * 4, 4); kernel_proc_copyin(pid, &parada, lp_img_addr(ei) + 54 * 4, 4); kernel_proc_copyin(pid, &trava, lp_img_addr(ei) + 55 * 4, 4); kernel_proc_copyin(pid, &camjogo, lp_img_addr(ei) + 58 * 4, 4); kernel_proc_copyin(pid, &fundo, lp_img_addr(ei) + 59 * 4, 4); kernel_proc_copyin(pid, &fundok, lp_img_addr(ei) + 63 * 4, 4); kernel_proc_copyin(pid, &cartao, lp_img_addr(ei) + 102 * 4, 4); kernel_proc_copyin(pid, &longe, lp_img_addr(ei) + 101 * 4, 4);   /* 'longe' = screen-fixed light (vg_sync_lap, EXT 101) */ kernel_proc_copyin(pid, &camada, lp_img_addr(ei) + 100 * 4, 4); { float cv = g_lp == &EXL ? 1.0f : 0.0f; if (!(g_lp == &EXB && (g_lite_on & 2))) kernel_proc_copyin(pid, &cv, lp_img_addr(ei) + CB_EXT * 4, 4); }   /* combo (EXT 103); (TEST86-LITE) never while "Lite + XRS" runs: its list sets 1 before gmont and 0 after (a host 0 in between = a frame of XRS on stale blocks) */ { uint32_t sg = (uint32_t)tune_num("cbsegura", 15.0f); if (sg > 255) sg = 255;   /* (TEST80) combo mask flags (EXT 106): bit 0 standing character, bit 1 'parado' rule, bits 8..15 character hold (frames) */
      uint32_t cf = (tune_num("cbpe", 1.0f) >= 0.5f ? 1u : 0u) | (tune_num("cbest", 0.0f) >= 0.5f ? 2u : 0u) | (tune_num("cbhist", 1.0f) >= 0.5f ? 4u : 0u) | (sg << 8);   /* (RC11) bit 2: character hysteresis */ static uint32_t cf_prev = 0xffffffffu;
      kernel_proc_copyin(pid, &cf, lp_img_addr(ei) + 106 * 4, 4);
      { uint32_t ic = IC_WORD(); static uint32_t ic_prev = 0xffffffffu;   /* (TEST81) world icons (EXT 107 bit 0; bit 1 = capture, cap_once only) */
        kernel_proc_copyin(pid, &ic, lp_img_addr(ei) + 107 * 4, 4);
        if (ic != ic_prev) { fprintf(f, "t=%d icones do mundo: %s (icones=%d EXT107=%u)\n", t, !g_ic_ok ? "sem o passe" : ic == 1u ? "ligado TEST90" : ic ? "ligado como a TEST86" : "desligado", (int)tune_num("icones", 1.0f), ic); ic_prev = ic; } }
      s2_write(pid, f, t, 0);   /* (TEST90 WP2) sombra2 live (EXT 113 = effective value) */
      { uint32_t ll = tune_num("lite_longe", 0.0f) >= 0.5f ? 1u : 0u; static uint32_t ll_prev = 0xffffffffu;   /* (TEST81-LITE) EXT 112 bit 0: Lite "longe" (screen-fixed light) */
        kernel_proc_copyin(pid, &ll, lp_img_addr(ei) + 112 * 4, 4);
        if (ll != ll_prev) { fprintf(f, "t=%d XRS Lite longe: %s\n", t, ll ? "ligado" : "desligado"); ll_prev = ll; } }
      if (cf != cf_prev && g_lp == &EXL) { fprintf(f, "t=%d combo mascara: personagem parada %s, parado->XRS %s, seguro %u quadros\n", t, cf & 1 ? "ligada" : "desligada (TEST79)", cf & 2 ? "ligado (TEST79)" : "desligado", sg); cf_prev = cf; } } /* words 32..40, 43..47 and 21..23 (41/42 = ring) */
    if (changed) { memcpy(prev, w, sizeof w); have_prev = 1;
      if (w[8]) fprintf(f, "t=%d tune: desconto=%.2f zoom=%.3f zona=%.2f ganho=%.2f preench=%.0f borrao=%.1f memoria=%.0f debug=%.0f desfoque=%.2f memvet=%.0f\n", t, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]);
      if (w[8]) fprintf(f, "t=%d tune2: nucleo=%.2f suave=%.2f detalhe=%.2f ftela=%.2f guarda=%.2f rampa=%.2f\n", t, v[10], v[11], v[12], v[13], v[14], v[15]);
      else fprintf(f, "t=%d tune: padrao (sem tune.txt)\n", t); }
  }
  if (g_lp && s->stage == 5) { int ri = -1; static uint32_t last = 0; static long tot = 0;   /* ring of the game camera -> camj_anel.txt */
    for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 4096 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) ri = (int)i;
    static uint32_t rg[4096];
    if (ri >= 0 && tot < 200000 && !kernel_proc_copyout(pid, lp_img_addr(ri), rg, sizeof rg)) {
      FILE *af = fopen("/data/lpz/camj_anel.txt", "a");
      if (af) { for (int k = 0; k < 64; k++) { uint32_t best = 0xffffffffu; int bi = -1;
          for (int j = 0; j < 64; j++) { uint32_t c = rg[j * 64]; if (c > last && c < best) { best = c; bi = j; } }
          if (bi < 0) break; const uint32_t *e = &rg[bi * 64]; float fv[64]; memcpy(fv, e, sizeof fv);
          fprintf(af, "%u %08x %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %u %08x %08x %.6f %u %u %08x %.0f %.2f %.2f %.2f %.0f %.2f %.2f %.2f %.0f %.2f %.2f %.5f %.0f %.4g %.4g %.4g %.4g %.4g %.0f %.0f\n", e[0], e[1], fv[2], fv[3], fv[4], fv[5], fv[6], fv[7], fv[8], fv[9], e[10], e[11], e[12], fv[13], e[14] & 0xffff, e[14] >> 16, e[15], fv[16], fv[17], fv[18], fv[19], fv[20], fv[21], fv[22], fv[23], fv[24], fv[25], fv[26], fv[27], fv[28], fv[29], fv[30], fv[31], fv[32], fv[33], fv[34], fv[35]);
          last = best; tot++; }
        fclose(af); } } }
  if (ei >= 0 && s->stage == 5 && t % 10 == 0) { static uint32_t pq[2]; uint32_t q[2] = {0, 0};
    if (!kernel_proc_copyout(pid, lp_img_addr(ei) + 56 * 4, q, 8) && q[0] > pq[0])
      fprintf(f, "t=%d controle (26t): leitura nova ja na GPU quando o previsto e montado: %u de %u quadros\n", t, q[1] - pq[1], q[0] - pq[0]);
    pq[0] = q[0]; pq[1] = q[1]; }
  /* /data/lpz/anel (content: N, default 1): N snapshots of the GPU ring (8 consecutive frames, real|output 480x270) to /data/lpz/anel_fotos */
  int ri = -1;
  if (g_lp) for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 768 && g_lp->images[i].h == 1728) ri = (int)i;
  if (ri >= 0 && ei >= 0 && s->stage == 5 && dev_on("/data/lpz/anel")) {
    int nf = 1; FILE *nfp = fopen("/data/lpz/anel", "r"); if (nfp) { if (fscanf(nfp, "%d", &nf) != 1) nf = 1; fclose(nfp); } remove("/data/lpz/anel");
    if (nf < 1) nf = 1; if (nf > 40) nf = 40;
    mkdir("/data/lpz/anel_fotos", 0777);
    size_t len = (size_t)768 * 1728 * 4; uint8_t *rb = malloc(len); int ok = 0;
    for (int k = 0; rb && k < nf; k++) {
      uint32_t one = 1, zero = 0, ex[64];
      kernel_proc_copyin(pid, &one, lp_img_addr(ei) + 42 * 4, 4); usleep(100000);   /* freeze (the frame in progress finishes) */
      int rc = kernel_proc_copyout(pid, lp_img_addr(ri), rb, len) | kernel_proc_copyout(pid, lp_img_addr(ei), ex, sizeof ex);
      kernel_proc_copyin(pid, &zero, lp_img_addr(ei) + 42 * 4, 4);
      if (!rc) { char pa[96]; snprintf(pa, sizeof pa, "/data/lpz/anel_fotos/%02d.rgba", k); FILE *o = fopen(pa, "wb"); if (o) { fwrite(rb, 1, len, o); fclose(o); }
        snprintf(pa, sizeof pa, "/data/lpz/anel_fotos/%02d.ext", k); o = fopen(pa, "wb"); if (o) { fwrite(ex, 1, sizeof ex, o); fclose(o); ok++; } }
      usleep(600000);
    }
    free(rb); fprintf(f, "t=%d anel: %d de %d fotos\n", t, ok, nf);
  }
#ifdef LPZ_AUTO_TEST
  static uint8_t aprev[66]; uint8_t a[66] = {0}; int n = 0;
  FILE *af = fopen("/data/lpz/auto_analogico", "r");
  if (af) { unsigned x, q; while (n < 32 && fscanf(af, "%u %u", &x, &q) == 2) { if (q == 0) continue; a[2 * n] = (uint8_t)(x > 255 ? 255 : x); a[2 * n + 1] = (uint8_t)(q > 255 ? 255 : q); n++; } fclose(af); }
  a[64] = (uint8_t)n;
  if (memcmp(aprev, a, sizeof a)) {
    uint8_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_n), 1);   /* disable before swapping the table */
    if (n) { uint8_t k0[2] = {0, 0}; kernel_proc_copyin(pid, a, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_rl), 64);
      kernel_proc_copyin(pid, k0, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_k), 2);
      kernel_proc_copyin(pid, &a[64], MH_STATE_ADDR + __builtin_offsetof(struct mh_state, auto_n), 1); }
    fprintf(f, "t=%d analogico automatico: %s (%d trechos)\n", t, n ? "ligado" : "desligado", n);
    memcpy(aprev, a, sizeof a);
  }
#endif
}
#endif
/* Recording (diagnostic): 60 captures, one per second, to /data/lpz/rec/NN_*.rgba */
static void record(pid_t pid, FILE *f, struct mh_state *s) {
  mkdir("/data/lpz/rec", 0777);
  notify("LPZ: recording 60 s");
  fprintf(f, "gravacao: comeco\n");
  struct timespec t0, tn; clock_gettime(CLOCK_MONOTONIC, &t0);
  int ok = 0;
  for (int i = 0; i < 60; i++) {
    char pre[64]; snprintf(pre, sizeof pre, "/data/lpz/rec/%02d_", i);
    ok += cap_once(pid, f, s, pre, 1);
    for (;;) { clock_gettime(CLOCK_MONOTONIC, &tn); if ((tn.tv_sec - t0.tv_sec) * 1000 + (tn.tv_nsec - t0.tv_nsec) / 1000000 >= (i + 1) * 1000) break; usleep(20000); }
  }
  fprintf(f, "gravacao: %d de 60 capturas\n", ok);
  notify("LPZ: recording finished");
}
/* GPU time of our list (GPU clock written at the start, before the build and at the end). */
static uint64_t g_ts_last0, g_ts_n, g_ts_sum, g_ts_max, g_ts_cmp_sum, g_ts_per_sum, g_ts_per_n;
static uint64_t g_prof_sum[24], g_prof_cnt[24];
static void gpu_time_sample(pid_t pid, struct mh_state *s) {
  uint64_t v[3]; if (kernel_proc_copyout(pid, s->va + g_lp->off_mark + 0x200, v, sizeof v)) return;
  if (!v[0] || v[0] == g_ts_last0 || v[2] < v[0] || v[2] - v[0] > 100000000ULL) return;
  if (g_ts_last0 && v[0] > g_ts_last0 && v[0] - g_ts_last0 < 10000000ULL) { g_ts_per_sum += v[0] - g_ts_last0; g_ts_per_n++; }
  g_ts_last0 = v[0];
  uint64_t d = v[2] - v[0]; g_ts_n++; g_ts_sum += d; if (d > g_ts_max) g_ts_max = d; g_st_lsum += d; g_st_ln++; g_ra_lsum += d; g_ra_ln++;
  if (v[1] > v[0] && v[1] < v[2]) g_ts_cmp_sum += v[2] - v[1];
  /* per-pass profile: marks at mk + 0x300; duration = until the next mark of this frame (or the end of the list) */
  uint64_t pt[24];
  if (g_prof_n > 0 && !kernel_proc_copyout(pid, s->va + g_lp->off_mark + 0x300, pt, sizeof pt)) {
    for (int a = 0; a < g_prof_n; a++) {
      if (pt[a] < v[0] || pt[a] > v[2]) continue;           /* mark from another frame (pass that did not run in this one) */
      uint64_t nx = v[2];
      for (int b = 0; b < g_prof_n; b++) if (b != a && pt[b] > pt[a] && pt[b] <= v[2] && pt[b] < nx) nx = pt[b];
      g_prof_sum[a] += nx - pt[a]; g_prof_cnt[a]++;
    }
  }
}
/* Timing measurement (measures only): with /data/lpz/medir_tempo, watches for 10 s:
 *   D = when our list (right after the game's frame on the GPU) writes the clock at its start (tsc);
 *   E = each game frame (blob ring): tsc, flips shown, tsc of the last flip, pending, limiter wait.
 * Output: /data/lpz/tempos.txt */
static void medir_tempo(pid_t pid, struct mh_state *s, FILE *lf) {
  if (!dev_on("/data/lpz/medir_tempo")) return;
  remove("/data/lpz/medir_tempo");
  if (!g_tsc_mhz) { uint64_t a0 = rd_tsc(); usleep(200000); g_tsc_mhz = (rd_tsc() - a0) / 200000.0; }
  enum { NMAX = 4000 };
  static uint64_t dt[NMAX], dv[NMAX]; static uint32_t dri[NMAX];
  static uint64_t et[NMAX], ef[NMAX], el[NMAX]; static uint32_t ei[NMAX], ep[NMAX], epa[NMAX], ew[NMAX], ec[NMAX];
  int nd = 0, ne = 0; uint64_t lastv = 0, loops = 0; uint32_t lri = 0;
  uint64_t t0 = rd_tsc(), tend = t0 + (uint64_t)(g_tsc_mhz * 10000000.0);
  { uint32_t r0; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ring_i), &r0, 4); lri = r0; }
  /* V/Z = time at which the game's VECTORS / DEPTH change in memory (read by the CPU: upper bound of when they are ready) */
  static uint64_t vt[NMAX], zt[NMAX]; int nv = 0, nz = 0; static uint32_t vprev[4][16], zprev[4][16];
  memset(vprev, 0, sizeof vprev); memset(zprev, 0, sizeof zprev);
  static uint64_t pt[NMAX]; int np = 0; uint64_t lastp = 0;   /* P = real end of the game's frame on the GPU (before our wait) */
  { uint64_t ta = s->va + g_lp->off_mark + 0x220, z = 0; kernel_proc_copyin(pid, &z, ta, 8); kernel_proc_copyin(pid, &ta, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ts_pre), 8); }
  for (;;) {
    uint64_t now = rd_tsc(); if (now > tend) break; loops++;
    uint64_t v = 0; uint32_t ri = 0;
    kernel_proc_copyout(pid, s->va + g_lp->off_mark + 0x200, &v, 8);
    uint64_t td = rd_tsc();
    if (v && v != lastv) { if (lastv && nd < NMAX) { dt[nd] = td; dv[nd] = v; dri[nd] = 0; nd++; } lastv = v; }
    { uint64_t pv = 0; kernel_proc_copyout(pid, s->va + g_lp->off_mark + 0x220, &pv, 8); uint64_t tp = rd_tsc();
      if (pv && pv != lastp) { if (lastp && np < NMAX) pt[np++] = tp; lastp = pv; } }
    for (int q = 0; q < 2; q++) {
      uint64_t a = g_ext_addr[q]; uint64_t sz = (uint64_t)g_ext_w[q] * g_ext_h[q] * 4; int mud = 0;
      if (!a || sz < 0x100000) continue;
      for (int c = 0; c < 4; c++) {
        uint32_t cur[16]; uint64_t off = (sz / 5 * (uint64_t)(c + 1)) & ~255ULL;
        if (kernel_proc_copyout(pid, a + off, cur, sizeof cur)) continue;
        uint32_t (*pr)[16] = q ? zprev : vprev;
        if (memcmp(cur, pr[c], sizeof cur)) { mud = 1; memcpy(pr[c], cur, sizeof cur); }
      }
      uint64_t tq = rd_tsc();
      if (mud) { if (q == 0 && nv < NMAX) vt[nv++] = tq; if (q == 1 && nz < NMAX) zt[nz++] = tq; }
    }
    kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ring_i), &ri, 4);
    if (nd > 0 && dri[nd - 1] == 0) dri[nd - 1] = ri;
    while (lri + 2 <= ri && ne < NMAX) {   /* 2 frames behind: the entry is complete by then */
      uint32_t r = lri & 31; uint64_t e[3]; uint32_t u[7];
      size_t base = __builtin_offsetof(struct mh_state, ring) + (size_t)r * sizeof(s->ring[0]);
      kernel_proc_copyout(pid, MH_STATE_ADDR + base, e, 24);
      kernel_proc_copyout(pid, MH_STATE_ADDR + base + 24, u, 28);
      et[ne] = e[0]; ef[ne] = e[1]; el[ne] = e[2]; ep[ne] = u[0]; ec[ne] = u[1]; ei[ne] = lri; ew[ne] = u[4]; epa[ne] = u[5]; ne++; lri++;
    }
  }
  { uint64_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ts_pre), 8); }
  FILE *o = fopen("/data/lpz/tempos.txt", "w");
  if (o) {
    fprintf(o, "tsc_mhz %.4f loops %lu dur_ms %.1f\n", g_tsc_mhz, loops, (rd_tsc() - t0) / g_tsc_mhz / 1000.0);
    for (int i = 0; i < ne; i++) fprintf(o, "E %u %lu %lu %lu %u %u %u %u\n", ei[i], et[i], ef[i], el[i], ep[i], epa[i], ew[i], ec[i]);
    for (int i = 0; i < nd; i++) fprintf(o, "D %lu %lu %u\n", dt[i], dv[i], dri[i]);
    for (int i = 0; i < np; i++) fprintf(o, "P %lu\n", pt[i]);
    for (int i = 0; i < nv; i++) fprintf(o, "V %lu\n", vt[i]);
    for (int i = 0; i < nz; i++) fprintf(o, "Z %lu\n", zt[i]);
    fclose(o);
  }
  fprintf(lf, "medir_tempo: %d entregas, %d carimbos D, %d fins reais P, %d mudancas V, %d Z, %lu leituras em 10 s\n", ne, nd, np, nv, nz, loops);
}
/* Summary/Debug counter: small text in a corner, drawn on the GPU by the same engine as the big menu (pass
 * hb2_ovm2_o: a 1024x1024 box). New list once a second, in 2 halves (32768 / 40960 words of the list buffer).
 * Hidden while any menu is open (the atlas lives in the small menu's image). */
static uint32_t g_olist[8192]; static int g_oslot; static uint64_t g_o_ms; static int g_o_tc = -1, g_o_ts = -1; static float g_o_ghz;
static void ot(int fo, float x, float y, const char *t, uint32_t c) { v_text(fo, x + 1.5f, y + 1.5f, t, "la", mg_rgba(0, 0, 0, 170)); v_text(fo, x, y, t, "la", c); }
static void otr(int fo, float xr, float y, const char *t, uint32_t c) { ot(fo, xr - v_tw(fo, t), y, t, c); }
static void ol(float x, float *y, float w, const char *k, const char *v, uint32_t vc) { ot(MGF_R17, x, *y, k, mg_rgba(205, 212, 218, 230)); otr(MGF_S17, x + w, *y, v, vc); *y += 23; }
static void osec(float x, float *y, const char *t) { *y += 5; ot(MGF_S16, x, *y, t, V_AC); *y += 21; }
/* Loading indicator: the XRS symbol (half disc + dot halftone) inside a dark circle, top-left. Shown while
 * frame generation starts until 60 holds (2 s in a row) and when the game stutters badly; goes away 2.5 s
 * after it settles. Drawn with the counter primitives, list rebuilt at ~15 Hz. */
/* (RC18) "XRS loading screen" Off (g_carreg 0): the indicator is not drawn; load_tick, the veil and the 60 FPS start are the same */
#define LD_VIS (g_load_on && g_carreg)
static int g_load_on, g_load_ph; static uint64_t g_load_until, g_load_ev, g_load_t0, g_load_leave;
static int g_load_sw; static char g_load_swt[40];   /* indicator for a mode switch */
/* (TEST79) slow option change without the veil (mid-list rebuild...): the same indicator ("APPLYING ..."), from the menu
 * closing until the new state runs, ending with "READY" instead of "60 FPS ON" */
static int g_busy, g_busy_ui;
static void busy_begin(FILE *f, const char *what) {
  if (g_busy || g_veil) return; g_busy = 1; g_busy_ui = 1; g_load_ph = 0; g_load_on = 0; g_load_sw = 1;
  snprintf(g_load_swt, sizeof g_load_swt, "%s", what); if (f) fprintf(f, "  bolinha: %s\n", what); }
static void busy_end(void) { g_busy = 0; }
#define LD_SW_END 2600.f
static int g_veil_rs; static uint64_t g_t_boot_ms, g_veil_sw;   /* (79) load timing: start of the frame gen / of the last switch */
static int g_veil = 1;   /* loading: only the real frame on screen, no counter; lifted when the game has loaded and the copy has picked its point */
static float ld_cl(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float ld_seg(float t, float a, float b) { return ld_cl((t - a) / (b - a)); }
static float ld_back(float p) { p -= 1; return 1 + 3.0f * p * p * p + 2.0f * p * p; }
static float ld_out(float p) { p = 1 - p; return 1 - p * p * p; }
static float ld_io(float p) { return p < .5f ? 4 * p * p * p : 1 - (-2 * p + 2) * (-2 * p + 2) * (-2 * p + 2) / 2; }
/* The indicator opens the "LPZ FRAMEGEN" strip, closes, opens "LOADING", closes and stays as a dot until the
 * veil lifts; then opens "60 FPS ON", closes, shrinks and goes away. */
#define LD_OPEN  420.f
#define LD_CLOSE 380.f
#define LD_HOLD3 1500.f
#define LD_SHRINK 300.f
/* Strip that repeats while loading: closes, dot for ~2.5 s, opens again with what is being done; the engine name follows the mode. */
static float g_ls_a = -1, g_ls_b = -1; static const char *g_ls_txt; static int g_ls_dots, g_ls_n; static char g_ls_buf[32];
static const char *ld_engine(void) { int m = g_set.modo; return m == 8 ? "XRS" : (m == 0 || m == 7) ? "MIHAWKGEN" : (m == 1 || m == 2 || m == 5 || m == 6) ? "LOSSLESS" : "FRAME GEN"; }
static void ld_next(float tt) {   /* open the next strip now */
  static int tun; g_ls_dots = 1;
  if (g_vg_hold) { g_ls_txt = (g_ls_n++ & 1) ? "LOADING" : "WAITING FOR THE GAME"; tun = 0; }
  else { if (tun++ & 1) g_ls_txt = "ALMOST THERE"; else { snprintf(g_ls_buf, sizeof g_ls_buf, "TUNING %s", ld_engine()); g_ls_txt = g_ls_buf; } }
  g_ls_a = tt; g_ls_b = tt + 2800; }
static void load_tick(uint64_t now, int can) {
  if (g_load_ph == 0) { if (can) { g_load_ph = 1; g_load_on = 1; g_load_t0 = now; g_load_leave = 0; g_ls_a = g_ls_b = -1; g_ls_n = 0; } return; }   /* on the first possible frame */
  if (g_load_ph == 1) {
    float tt = (float)(now - g_load_t0);
    if (!g_veil && !g_busy) {   /* veil lifted (and no slow change running): the open strip closes now; then "60 FPS ON", close and go away */
      if (!g_load_leave) { float e = tt;
        if (tt < (g_load_sw ? LD_SW_END : 6400.f)) e = (g_load_sw ? LD_SW_END : 6400.f) + LD_CLOSE;   /* LPZ FRAMEGEN / LOADING (or SWITCHING) end normally */
        else if (g_ls_a >= 0 && tt < g_ls_b + LD_CLOSE) { if (tt < g_ls_b) g_ls_b = tt; e = g_ls_b + LD_CLOSE; }
        g_load_leave = g_load_t0 + (uint64_t)e + 150; }
      if (now >= g_load_leave + (uint64_t)(LD_HOLD3 + LD_CLOSE + LD_SHRINK)) { g_load_ph = 2; g_load_on = 0; g_busy_ui = 0; }
      return; }
    if (tt >= (g_load_sw ? LD_SW_END : 6400.f) + LD_CLOSE + 2500.f && (g_ls_a < 0 || tt >= g_ls_b + LD_CLOSE + 2500.f)) ld_next(tt);
    return; }
  if (now - g_load_ev < 250) return; g_load_ev = now;
  int fg = g_st_tela10 > g_st_real10 + 80;   /* generating frames */
  int steady = fg && g_st_tela10 >= 570 && g_st_skip <= 1;
  int stut = fg && (g_st_skip >= 4 || g_st_tela10 < 480 || g_st_ftmax > 60.0f);
  if (stut) { g_load_on = 1; g_load_until = now + 2500; }
  else if (g_load_on && now > g_load_until && steady) g_load_on = 0;
}
static uint32_t ld_a(uint32_t c, float a) { return (c & 0xffffffu) | (uint32_t)((float)(c >> 24) * ld_cl(a) + .5f) << 24; }
/* Active strip right now: text, with dots, open amount (0..1). */
static int ld_strip(float tt, float tl, const char **s, int *dots, float *pr) {
  struct { float a, b; const char *s; int d; } S[4] = {{350, 2500, "LPZ FRAMEGEN", 0}, {3600, 6400, "LOADING", 1}, {g_ls_a, g_ls_b, g_ls_txt, g_ls_dots}, {tl, tl + LD_HOLD3, g_busy_ui ? "READY" : "60 FPS ON", 0}};
  if (g_load_sw) { S[0].a = 300; S[0].b = LD_SW_END; S[0].s = g_load_swt; S[0].d = 1; S[1].a = -1; }   /* mode switch: "SWITCHING TO ..." only */
  for (int i = 0; i < 4; i++) { if (S[i].a < 0 || !S[i].s) continue;
    if (tt >= S[i].a && tt < S[i].b + LD_CLOSE) { *s = S[i].s; *dots = S[i].d;
      *pr = tt < S[i].b ? ld_out(ld_seg(tt, S[i].a, S[i].a + LD_OPEN)) : 1 - ld_io(ld_seg(tt, S[i].b, S[i].b + LD_CLOSE));
      if (tt >= S[i].b && S[i].b - S[i].a < LD_OPEN) *pr *= ld_out(ld_seg(S[i].b, S[i].a, S[i].a + LD_OPEN));   /* closed before fully opening */
      return 1; } }
  return 0; }
static int load_anim(uint64_t now) {   /* strip opening/closing or the dot leaving: the counter list goes up to ~60 Hz */
  if (g_load_ph != 1) return 0;
  float tt = (float)(now - g_load_t0), tl = g_load_leave ? (float)(g_load_leave - g_load_t0) : -1; const char *s; int d; float pr;
  return tt < 400.f || ld_strip(tt, tl, &s, &d, &pr) || g_load_leave; }
static void load_draw(uint64_t now) {
  const float cx = 136, cy = 124, SP = 5.2f;   /* 4K: centre (68,62) and radius 28 at 1080p */
  float tt = g_load_ph == 1 ? (float)(now - g_load_t0) : 1e9f, sc = 1;
  float tl = g_load_ph == 1 && g_load_leave ? (float)(g_load_leave - g_load_t0) : -1;
  if (g_load_ph == 1) sc = ld_back(ld_seg(tt, 0, 250));
  if (tl >= 0) sc *= 1 - ld_io(ld_seg(tt, tl + LD_HOLD3 + LD_CLOSE, tl + LD_HOLD3 + LD_CLOSE + LD_SHRINK));   /* shrink only */
  if (sc <= 0.02f) return;
  const char *txt = 0; int dots = 0; float pr = 0, L = 0, tw = 0;
  if (g_load_ph == 1 && ld_strip(tt, tl, &txt, &dots, &pr)) {
    char ch[2] = {0, 0}; for (const char *p = txt; *p; p++) { ch[0] = *p; tw += mg_text_w(MGF_S16, ch) + SP; } tw -= SP;
    L = (tw + 70 + (dots ? 118 : 0)) * pr; }
  uint32_t BG = mg_rgba(20, 24, 32, 225), BL = mg_rgba(32, 214, 232, 255);
  float RB = 56 * sc, R = 36 * sc;
  mg_line(cx, cy, cx + L, cy, 2 * RB, BG);   /* a single piece (capsule): with L = 0 it is the dot's disc */
  if (txt && L > 1) {
    float edge = cx + L + 44, x = cx + 56 + 28; char ch[2] = {0, 0};   /* each letter appears as the strip passes it */
    for (const char *p = txt; *p; p++) { ch[0] = *p; float w = mg_text_w(MGF_S16, ch), va = ld_cl((edge - (x + w)) / 30);
      if (va > 0) mg_text(MGF_S16, x, cy, ch, "lm", ld_a(mg_rgba(150, 222, 232, 205), va)); x += w + SP; }
    if (dots) { float lit = fmodf((float)now / 110.f, 10.f) - 2.f;   /* the light runs along the dot trail */
      for (int k = 0; k < 6; k++) { float r = (2.4f - 1.7f * k / 6) * 2, xx = x + 24 + k * 18, va = ld_cl((edge - xx) / 30);
        float a = (50 + 140 * fmaxf(0, 1 - fabsf(k - lit) / 2.5f)) / 255.f; if (va > 0) mg_ring(xx, cy, r / 2, r, ld_a(BL, a * va)); } } }
  for (int k = 0; k < 16; k++) {   /* left half disc (90..270 degrees), slightly overlapping triangles */
    float a0 = 1.5707963f + 3.1415927f * k / 16 - 0.02f, a1 = 1.5707963f + 3.1415927f * (k + 1) / 16 + 0.02f;
    mg_tri(cx, cy, cx + R * cosf(a0), cy - R * sinf(a0), cx + R * cosf(a1), cy - R * sinf(a1), BL); }
  mg_rect(cx - R * 0.7f, cy - R * 0.7f, cx, cy + R * 0.7f, BL);   /* solid core: the fan tip would leave a dark spot */
  float p = (float)(now % 2400) / 2400.0f, gap = R * 0.08125f, x0 = cx + gap / 2, st = 2 * R / 10;
  for (int j = 0; j < 10; j++) { float y = cy - R + st * (j + 0.5f);
    for (int i = 0; i < 10; i++) { float x = x0 + st * 0.5f + i * st; if (x > cx + R) break;
      float t = (x - x0) / R, r = st * fmaxf(0.18f, 0.42f * (1 - t));
      if (sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) + r * 0.6f > R) continue;
      float kk = fabsf(j - 4.5f) * 0.008f, inn = ld_back(ld_seg(p, 0.06f + i * 0.07f + kk, 0.20f + i * 0.07f + kk));
      float ou = ld_seg(p, 0.80f + i * 0.03f, 0.92f + i * 0.03f); ou = 1 - (1 - ou) * (1 - ou) * (1 - ou);
      float s2 = inn * (1 - ou); if (s2 <= 0.02f) continue; float rr = r * s2;
      mg_ring(x, y, rr / 2, rr, BL); } }
}
/* FPS card: opaque card in a corner, "60 FPS | 30 GAME" and below it CPU and GPU temperature (SoC sensor) with a green/amber/red dot. */
static void card_rrect(float x0, float y0, float x1, float y1, float r, uint32_t c) {
  for (int i = 0; i < (int)r; i++) { float dy = r - (i + 0.5f), dx = r - sqrtf(r * r - dy * dy);
    mg_rect(x0 + dx, y0 + i, x1 - dx, y0 + i + 1, c); mg_rect(x0 + dx, y1 - i - 1, x1 - dx, y1 - i, c); }
  mg_rect(x0, y0 + (int)r, x1, y1 - (int)r, c); }
static uint32_t card_tc(int t, int warm, int hot) { return t >= hot ? mg_rgba(235, 90, 80, 255) : t >= warm ? mg_rgba(236, 172, 64, 255) : mg_rgba(110, 224, 150, 255); }
static float card_temp(float x, float y, const char *lab, int t, int warm, int hot) {   /* "CPU 62 C" entry; returns the end x */
  uint32_t LB = mg_rgba(170, 180, 188, 225), VW = mg_rgba(230, 236, 240, 240); char v[16];
  x += mg_text(MGF_S16, x, y, lab, "lm", LB) + 10;
  mg_ring(x + 6, y, 3, 6, t > 0 ? card_tc(t, warm, hot) : LB); x += 12 + 10;   /* dot (disc of radius 6) */
  if (t > 0) snprintf(v, sizeof v, "%d", t); else snprintf(v, sizeof v, "-");
  x += mg_text(MGF_S16, x, y, v, "lm", VW) + 5;
  if (t > 0) { mg_ring(x + 4, y - 9, 4, 2.4f, VW); x += 12; x += mg_text(MGF_S16, x, y, "C", "lm", VW); }   /* degree sign: small ring (the font has none) */
  return x; }
static void card_draw(void) {
  char a[16], b[16]; float scr = g_st_tela10 / 10.0f, game = g_st_real10 / 10.0f;
  snprintf(a, sizeof a, "%.0f", scr); snprintf(b, sizeof b, "%.0f", game);
  const float PX = 32; float Y0 = 40;   /* 0 top centre (default), 1 top left, 2 top right; all at the top edge */
  float wa = mg_text_w(MGF_B32, a), wf = mg_text_w(MGF_S16, "FPS"), wb = mg_text_w(MGF_S20, b), wg = mg_text_w(MGF_S16, "GAME");
  float w1 = wa + 10 + wf + 24 + 2 + 24 + wb + 8 + wg;
  float w2 = mg_text_w(MGF_S16, "CPU") + 10 + 22 + mg_text_w(MGF_S16, "88") + 5 + 12 + mg_text_w(MGF_S16, "C") + 32
           + mg_text_w(MGF_S16, "GPU") + 10 + 22 + mg_text_w(MGF_S16, "88") + 5 + 12 + mg_text_w(MGF_S16, "C");
  float W = (w1 > w2 ? w1 : w2) + 2 * PX, H = 140, X0 = g_ovpos == 2 ? 3840 - 80 - W : g_ovpos == 1 ? 80 : 1920 - W / 2;
  card_rrect(X0, Y0, X0 + W, Y0 + H, 32, mg_rgba(16, 20, 28, 255));   /* opaque, so the frame behind does not show through */
  g_card_b0 = (uint32_t)(X0 - 3) | (uint32_t)(Y0 - 3) << 16; g_card_b1 = (uint32_t)(X0 + W + 3) | (uint32_t)(Y0 + H + 3) << 16;
  float yb = Y0 + 76, x = X0 + PX;
  mg_text(MGF_B32, x, yb, a, "ls", mg_rgba(244, 247, 249, 255)); x += wa + 10;
  mg_text(MGF_S16, x, yb - 2, "FPS", "ls", mg_rgba(32, 214, 232, 245)); x += wf + 24;
  mg_rect(x, yb - 44, x + 2, yb - 4, mg_rgba(255, 255, 255, 60)); x += 2 + 24;
  mg_text(MGF_S20, x, yb, b, "ls", mg_rgba(220, 226, 230, 235)); x += wb + 8;
  mg_text(MGF_S16, x, yb - 2, "GAME", "ls", mg_rgba(160, 170, 178, 225));
  mg_rect(X0 + PX, Y0 + 96, X0 + W - PX, Y0 + 98, mg_rgba(255, 255, 255, 40));
  float yt = Y0 + 119; x = X0 + PX;
  x = card_temp(x, yt, "CPU", g_o_tc, 75, 85) + 32;
  card_temp(x, yt, "GPU", g_o_ts, 80, 90);
}
static void ovl_build(void) {
  uint32_t OK_ = mg_rgba(110, 224, 150, 255), W_ = mg_rgba(242, 245, 248, 255), AM_ = mg_rgba(236, 172, 64, 255), MU_ = mg_rgba(205, 212, 218, 230);
  char a[64], b[64], c[64]; float scr = g_st_tela10 / 10.0f, game = g_st_real10 / 10.0f;
  uint32_t tot = g_st_ok + g_st_skip; int pct = tot ? (int)(100.0f * g_st_ok / tot + .5f) : 100;
  char tc[16], tsoc[16]; if (g_o_tc > 0) snprintf(tc, sizeof tc, "%d C", g_o_tc); else snprintf(tc, sizeof tc, "-"); if (g_o_ts > 0) snprintf(tsoc, sizeof tsoc, "%d C", g_o_ts); else snprintf(tsoc, sizeof tsoc, "-");
  mg_begin(); g_card_b0 = g_card_b1 = 0;
  if (LD_VIS) { struct timespec tq; clock_gettime(CLOCK_MONOTONIC, &tq); load_draw((uint64_t)tq.tv_sec * 1000 + tq.tv_nsec / 1000000); return; }
  if (g_ovmode == 1) { card_draw(); return; }   /* FPS card */
  if (g_ovmode == 2) {
    float W = 420, x = g_ovpos == 2 ? 1920 - 40 - W : g_ovpos == 1 ? 40 : 960 - W / 2, y = 20;   /* 0 centre, 1 left, 2 right, at the top edge */
    { float X0 = 2 * x - 24, Y0 = 2 * y - 16, X1 = 2 * (x + W) + 24, Y1 = 2 * (y + 45) + 16;   /* opaque panel + registered box: frame generation leaves the text alone */
      card_rrect(X0, Y0, X1, Y1, 24, mg_rgba(16, 20, 28, 255));
      g_card_b0 = (uint32_t)(X0 - 3) | (uint32_t)(Y0 - 3) << 16; g_card_b1 = (uint32_t)(X1 + 3) | (uint32_t)(Y1 + 3) << 16; }
    snprintf(a, sizeof a, "%.0f", scr); ot(MGF_B28, x, y, a, W_); ot(MGF_S16, x + v_tw(MGF_B28, a) + 6, y + 11, "FPS", MU_);
    float xx = x + 96;
    if (g_st_sync) snprintf(b, sizeof b, "game %.0f  \xC2\xB7  on time %d%%", game, pct); else snprintf(b, sizeof b, "game %.0f", game);
    ot(MGF_R17, xx, y + 2, b, pct >= 95 ? OK_ : AM_);
    if (g_bmid_ok) snprintf(c, sizeof c, "CPU %s  \xC2\xB7  SoC %s  \xC2\xB7  GPU %.1f ms", tc, tsoc, g_bmid_ms); else snprintf(c, sizeof c, "CPU %s  \xC2\xB7  SoC %s", tc, tsoc);
    ot(MGF_R17, xx, y + 23, c, MU_);
    return; }
  float w = 330, x = g_ovpos == 2 ? 1920 - 40 - w : g_ovpos == 1 ? 40 : 960 - w / 2, y = 20;
  { int nl = 1 + (g_st_sync ? 3 : 0) + (g_st_ftavg > 0) + (g_bmid_ok ? 2 : 0) + (g_st_ln ? 1 : 0) + 1 + 1 + (g_o_ghz > 0) + 1;   /* Debug height: the lines below */
    float h = 22 + 4 * 26 + nl * 23, X0 = 2 * x - 24, Y0 = 2 * y - 16, X1 = 2 * (x + w) + 24, Y1 = 2 * (y + h) + 16;   /* opaque panel + registered box (same as Summary) */
    card_rrect(X0, Y0, X1, Y1, 24, mg_rgba(16, 20, 28, 255));
    g_card_b0 = (uint32_t)(X0 - 3) | (uint32_t)(Y0 - 3) << 16; g_card_b1 = (uint32_t)(X1 + 3) | (uint32_t)(Y1 + 3) << 16; }
  ot(MGF_S16, x, y, "LPZ DEBUG", AM_);
#ifdef LPZ_TEST_CODE
  otr(MGF_R17, x + w, y, "TEST " LPZ_TEST_CODE, mg_rgba(150, 160, 170, 220));
#endif
  y += 22;
  osec(x, &y, "FRAMES");
  snprintf(a, sizeof a, "%.1f / %.1f", scr, game); ol(x, &y, w, "Screen / game FPS", a, W_);
  if (g_st_sync) { snprintf(a, sizeof a, "%u/%u (%d%%)", g_st_ok, tot, pct); ol(x, &y, w, "Generated on time", a, pct >= 95 ? OK_ : AM_);
    uint32_t sk = 0; for (int i = 0; i < 10; i++) sk += g_st_skip10[i]; snprintf(a, sizeof a, "%u", sk); ol(x, &y, w, "Skipped (last 10 s)", a, sk ? AM_ : OK_); }
  if (g_st_ftavg > 0) { snprintf(a, sizeof a, "%.1f/%.1f/%.1f", g_st_ftmin, g_st_ftavg, g_st_ftmax); ol(x, &y, w, "Frame time min/avg/max", a, g_st_ftmax > 40 ? AM_ : W_); }
  if (g_st_sync) { snprintf(a, sizeof a, "%.1f ms", g_st_slack); ol(x, &y, w, "Slack before flip", a, g_st_slack < 2 ? AM_ : W_); }
  osec(x, &y, "GPU");
  if (g_bmid_ok) { snprintf(a, sizeof a, "%.2f ms", g_bmid_ms); ol(x, &y, w, "Frame gen (middle)", a, W_); }
  if (g_st_ln) { snprintf(a, sizeof a, "%.2f ms", g_st_list_ms); ol(x, &y, w, "Our list (real)", a, W_); }
  if (g_bmid_ok) { snprintf(a, sizeof a, "%d%%", (int)(g_bmid_ms / 8.0f * 100 + .5f)); ol(x, &y, w, "Budget used", a, g_bmid_ms > 5 ? AM_ : W_); }
  osec(x, &y, "INPUT");
  ol(x, &y, w, "Latency mode", g_set.fila == 3 ? "Smoother" : g_set.fila ? "Lower lag" : "Unlimited", W_);
  osec(x, &y, "SYSTEM");
  snprintf(a, sizeof a, "%s / %s", tc, tsoc); ol(x, &y, w, "CPU / SoC", a, W_);
  if (g_o_ghz > 0) { snprintf(a, sizeof a, "%.1f GHz", g_o_ghz); ol(x, &y, w, "CPU clock", a, W_); }
  snprintf(a, sizeof a, "%d%% (%dp)", RES_VAL[g_set.res], 2160 * RES_VAL[g_set.res] / 100); ol(x, &y, w, "Render res", a, W_);
}
/* Loading veil: until the game has really loaded the screen shows only the real frame and the counter shows only
 * the loading indicator. Lifted 2 s after the vectors are valid.
 * (RC25c) Only the XRS waits for the copy: not the engines in XRS Sync timing (sy_nomet), not with frame generation Off (the copy is
 * chosen with the mid list running; the veil comes back for that when it is turned On). Limit by the clock: t counts loop turns, and
 * a turn with a memory search takes ~7 s. */
#define VEIL_MAX_MS 60000u
static void veil_tick(pid_t pid, FILE *f, int t, int kind, int stage) {
  static int t_ok = -1, fgoff; static uint64_t m_free; uint64_t now = mono_ms();
  if (g_veil_rs) { g_veil_rs = 0; t_ok = -1; m_free = 0; fgoff = 0; }   /* veil again when returning to XRS */
  if (stage != 5) return;
  const int xrs = kind == 10 && !sy_nomet(), wait = xrs && g_vc_fase < 2 && !g_sub_fail;
  if (!g_veil) {
    if (!fgoff || !g_set.fg) return;
    fgoff = 0; if (!wait) return;
    g_veil = 1; t_ok = -1; m_free = 0; g_veil_sw = now; g_load_ph = 0; g_load_on = 0; g_load_sw = 1; snprintf(g_load_swt, sizeof g_load_swt, "SWITCHING TO %s", ld_engine());
    uint32_t o = 1; kernel_proc_copyin(pid, &o, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, veil), 4);
    fprintf(f, "t=%d frame gen ligada sem a copia dos vetores escolhida: veu ate escolher\n", t); return; }
  if (!g_vg_hold && !m_free) m_free = now;
  int ok = !g_vg_hold && (!wait || !g_set.fg), tmo = m_free && now - m_free >= VEIL_MAX_MS;
  if (!ok && !tmo) { t_ok = -1; return; }
  if (t_ok < 0) t_ok = t;
  if (t - t_ok < (g_rapido ? 1 : 2) && !tmo) return;   /* (79) rapido: 1 s after the vectors are valid (was 2) */
  if (!g_set.fg) { fgoff = 1; g_load_ph = 2; g_load_on = 0; }   /* no "60 FPS ON" */
  g_veil = 0; uint32_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, veil), 4);
  fprintf(f, "t=%d carregou: veu fora (%s), 60 e contador liberados - %.1f s desde %s (rapido %d)\n", t, ok ? (!g_set.fg ? "frame gen Off" : kind == 10 && !xrs ? "Lossless/MihawkGen no tempo do Sync: nao espera a copia" : kind == 10 ? (g_sub_fail ? "SEM A COPIA DOS VETORES" : g_vc_fase == 2 ? "copia escolhida" : "vetores do jogo") : "vetores prontos") : "tempo maximo",
          (mono_ms() - (g_veil_sw ? g_veil_sw : g_t_boot_ms)) / 1000.0, g_veil_sw ? "a troca" : "a abertura da frame gen", g_rapido);
  g_veil_sw = 0;
  /* no system notification: the "60 FPS ON" strip tells the player */
}
static void ovl_present(pid_t pid, FILE *f, uint64_t now_ms) {
  load_tick(now_ms, g_big_ok && !g_menu_open && !g_big && g_big_ui == 0 && g_bimg_l >= 0);   /* loading indicator */
  static int was_load; int lchg = was_load != LD_VIS; was_load = LD_VIS;
  int want = ((g_ovmode >= 1 && !g_veil) || LD_VIS) && g_big_ok && !g_menu_open && !g_big && g_big_ui == 0 && g_bimg_l >= 0;
  if (!want) { if (g_ovl_on) { g_ovl_on = 0; ui_push(pid); } return; }
  if (g_ovl_on && !lchg && now_ms - g_o_ms < (LD_VIS ? (load_anim(now_ms) ? 16u : 66u) : 1000u)) return;
  if (!g_atlas_ok) { if (upload(pid, lp_img_addr(g_bimg_a), MG_ATLAS, sizeof MG_ATLAS, f, "atlas") != 0) return; g_atlas_ok = 1; }
  g_o_ms = now_ms;
  { int t; if (!sceKernelGetCpuTemperature(&t)) g_o_tc = t; if (!sceKernelGetSocSensorTemperature(0, &t)) g_o_ts = t; long hz = sceKernelGetCpuFrequency(); if (hz > 0) g_o_ghz = hz / 1e9f; }
  if (g_st_ln) { g_st_list_ms = (float)(g_st_lsum / (double)g_st_ln / 100000.0); g_st_lsum = g_st_ln = 0; }
  ovl_build(); int nw = mg_finish(g_olist, (int)(sizeof g_olist / 4));
  int ns = g_oslot ^ 1;
  if (nw <= 0 || upload(pid, lp_img_addr(g_bimg_l) + (uint64_t)(32768 + ns * 8192) * 4, g_olist, (uint64_t)nw * 4, f, 0) != 0) return;
  g_oslot = ns; g_ovl_lb = 32768u + (uint32_t)ns * 8192u; g_ovl_x = (LD_VIS && g_load_ph == 1) ? 0u : g_ovpos == 2 ? 3840u - 1024u : g_ovpos == 1 ? 0u : 1920u - 512u; /* 1024 px window of the counter pass; the loading indicator needs the left window */
  if (!g_ovl_on) fprintf(f, "contador %s ligado\n", LD_VIS ? "bolinha" : g_ovmode == 1 ? "FPS (cartao)" : g_ovmode == 2 ? "Summary" : "Debug");
  if (lchg) fprintf(f, "bolinha %s (fase %d, tela %.1f, pulados %u, troca max %.0f ms)\n", g_load_on ? "ligada" : "desligada", g_load_ph, g_st_tela10 / 10.0, g_st_skip, g_st_ftmax);
  g_ovl_on = 1; ui_push(pid);
}
static void gpu_time_report(FILE *f) {
  if (!g_ts_n) return;
  /* clock: assume 100 MHz; check against the interval between frames (should be ~33.3 ms) */
  double per = g_ts_per_n ? (double)g_ts_per_sum / g_ts_per_n / 100000.0 : 0;
  fprintf(f, "GPU nossa lista: media %.2f ms, max %.2f ms, parte com vetores (+contador) %.2f ms (%lu quadros; intervalo entre quadros %.1f ms a 100 MHz)\n",
          g_ts_sum / (double)g_ts_n / 100000.0, g_ts_max / 100000.0, g_ts_cmp_sum / (double)g_ts_n / 100000.0, g_ts_n, per);
  fprintf(f, "perfil (passe:grupos=ms):");
  for (int a = 0; a < g_prof_n; a++) {
    const struct lp_pass *p = &g_lp->passes[g_prof_pass[a]];
    if (g_prof_cnt[a] && (uint32_t)g_prof_pass[a] < g_lp->npasses) { const char *nm = g_lp == &EXB ? fn_name(p->k) : 0;   /* (TEST92-BLUR2) mbl2 by name */
      if (nm) fprintf(f, " %d:%s:%ux%u=%.2f", g_prof_pass[a], nm, p->gx, p->gy, g_prof_sum[a] / (double)g_prof_cnt[a] / 100000.0);
      else fprintf(f, " %d:k%d:%ux%u=%.2f", g_prof_pass[a], p->k, p->gx, p->gy, g_prof_sum[a] / (double)g_prof_cnt[a] / 100000.0); }
    g_prof_sum[a] = g_prof_cnt[a] = 0;
  }
  fputc(10, f);
  g_ts_n = g_ts_sum = g_ts_max = g_ts_cmp_sum = g_ts_per_sum = g_ts_per_n = 0;
}
/* During play, checks what frame generation needs (motion blur off, internal resolution set by LPZ, up to 60%).
 * If another payload changed it, restore with the game frozen for a moment and notify once. */
static int g_enf_warned;
/* (RC9) Dynamic resolution: see res_auto_tick. g_res_low = current step below the player's resolution (0 = none). */
static int g_res_auto = -1, g_res_low = 0;
/* Light diagnostic: once, ~60 s after frame generation starts. Lists the render-size textures in
 * /data/lpz/diag_luz.txt and copies up to 16 colour candidates raw (tiled as on the GPU). */
static void diag_luz(pid_t pid, FILE *f, int t) {
  FILE *q = fopen("/data/lpz/diag_luz.txt", "w"); if (!q) return;
  int ord[96], nc = 0;
  for (int j = 0; j < g_nlx; j++) {
    fprintf(q, "%d base=%#lx fmt=%u sw=%u %ux%u w6=%#x meta=%#x vezes=%u\n", j, g_lx[j].base, g_lx[j].fmt, g_lx[j].sw, g_lx[j].w, g_lx[j].h, g_lx[j].w6, g_lx[j].w7, g_lx[j].n);
    if (g_lx[j].fmt != 22 && g_lx[j].fmt != 29 && g_lx[j].fmt > 15) ord[nc++] = j; }
  for (int a = 0; a < nc; a++) for (int b = a + 1; b < nc; b++) if (g_lx[ord[b]].n > g_lx[ord[a]].n) { int z = ord[a]; ord[a] = ord[b]; ord[b] = z; }
  if (nc > 16) nc = 16;
  if (g_game_paused || !nc) { fprintf(q, "(nada copiado: %s)\n", nc ? "jogo pausado" : "sem candidatas de cor"); fclose(q); return; }
  size_t mx = 0; for (int a = 0; a < nc; a++) { size_t z = (size_t)g_lx[ord[a]].w * g_lx[ord[a]].h * (g_lx[ord[a]].fmt == 71 ? 8 : 4); if (z > mx) mx = z; }
  uint8_t *bb = malloc(mx); if (!bb) { fprintf(q, "(sem memoria na CPU)\n"); fclose(q); return; }
  int frozen = !kill(pid, SIGSTOP); g_self_stop = frozen;
  if (!frozen || find_game() != pid) { if (frozen) kill(pid, SIGCONT); g_self_stop = 0; free(bb); fprintf(q, "(nao congelou)\n"); fclose(q); return; }
  for (int a = 0; a < nc; a++) { int j = ord[a]; size_t z = (size_t)g_lx[j].w * g_lx[j].h * (g_lx[j].fmt == 71 ? 8 : 4); char nm[96];
    int ok = vm_covers(pid, g_lx[j].base, z) == 1 && !kernel_proc_copyout(pid, g_lx[j].base, bb, z);
    fprintf(q, "copia %d (base %#lx fmt %u sw %u %ux%u, %zu bytes): %s\n", j, g_lx[j].base, g_lx[j].fmt, g_lx[j].sw, g_lx[j].w, g_lx[j].h, z, ok ? "ok" : "falhou");
    if (!ok) continue;
    snprintf(nm, sizeof nm, "/data/lpz/luz_%d_fmt%u.raw", j, g_lx[j].fmt); FILE *o = fopen(nm, "wb"); if (o) { fwrite(bb, 1, z, o); fclose(o); } }
  kill(pid, SIGCONT); g_self_stop = 0; free(bb); fclose(q);
  fprintf(f, "t=%d diag luz: %d texturas listadas, %d candidatas copiadas (diag_luz.txt)\n", t, g_nlx, nc);
}

/* (RC9) one step of the dynamic resolution: 0 = the player's resolution, then 60 / 55 / 50% below it (-1 = no lower step) */
static int res_step_pct(int k) { static const int ST[3] = {60, 55, 50}; int b = RES_VAL[g_res_boot], n = 0; if (!k) return b;
  for (int i = 0; i < 3; i++) if (ST[i] < b && ++n == k) return ST[i]; return -1; }
static void res_auto_write(pid_t pid, FILE *f, int t, int pct, int down) {
  static const uint8_t RO[18] = {0xc4, 0xe2, 0x79, 0x18, 0x05, 0x23, 0x0c, 0x99, 0x03, 0xc5, 0xf8, 0x13, 0x87, 0x90, 0x00, 0x00, 0x00, 0xc3};
  static const uint8_t RT[13] = {0x89, 0x87, 0x90, 0x00, 0x00, 0x00, 0x89, 0x87, 0x94, 0x00, 0x00, 0x00, 0xc3};
  uint8_t want[18], cur[18]; float fv = pct / 100.0f;
  want[0] = 0xb8; memcpy(want + 1, &fv, 4); memcpy(want + 5, RT, 13);
  if (g_game_paused || find_game() != pid) return;
  if (kernel_proc_copyout(pid, BASE + 0x62eadc0u, cur, 18) || !(!memcmp(cur, RO, 18) || (cur[0] == 0xb8 && !memcmp(cur + 5, RT, 13)))) return;   /* another patch: leave it */
  if (!memcmp(cur, want, 18)) return;
  int frozen = !kill(pid, SIGSTOP); g_self_stop = frozen; if (!frozen) { g_self_stop = 0; return; }
  if (!kernel_proc_copyout(pid, BASE + 0x62eadc0u, cur, 18) && (!memcmp(cur, RO, 18) || (cur[0] == 0xb8 && !memcmp(cur + 5, RT, 13)))) write_code(pid, BASE + 0x62eadc0u, want, 18);
  kill(pid, SIGCONT); g_self_stop = 0;
  (void)f; (void)t; (void)down;
}
/* (RC9) Dynamic resolution (menu "Dynamic resolution", config res_dyn, default off; no test file), predictive. Steps: the player's
 * resolution, then 60 / 55 / 50%. Signal, once per loop second: the busy ms of the game frames (g_bz, budget 33.3 ms): mean, p90 and
 * the trend (slope of the 1 s means over the last 3 s), plus late frames and XRS skips/slack as before.
 *  - down early: p90 > 31.5, or trend > +0.5 ms/s with mean > 29, or late >= 10%, or skips >= 1, or slack < 2.5 ms 2 s in a row;
 *  - up only if the prediction fits: p90 x (next/cur)^2 < 29.5 ms for "wait" seconds (8, doubles after a bounce, up to 64);
 *  - CPU guard: 3 s after a down step, if the mean did not drop by 40% of the predicted gain the slowdown is not the resolution:
 *    back up and no down step for 30 s. */
static double g_ra_ms;
static void res_auto_tick(pid_t pid, FILE *f, int t, unsigned pul, double fol) {
  static int wait = 8, t_up = -1000, t_dn = -1000, good = 0, bad = 0, t_nodown = -1000, chk = 0, mhn = 0; static double mh[3], m_before, gain_pred, s_before;
  int on = g_res_dyn && !lp_out_small() && !g_native && res_step_pct(1) > 0;
  if (!on && g_res_auto < 0) g_res_auto = 0;   /* off from the start: nothing to log */
  if (on != g_res_auto) { g_res_auto = on;
    if (on) { char ch[32]; int n = snprintf(ch, sizeof ch, "%d%%", res_step_pct(0)); for (int k = 1; res_step_pct(k) > 0 && n < 24; k++) n += snprintf(ch + n, sizeof ch - n, "/%d%%", res_step_pct(k));
      fprintf(f, "t=%d res auto: %s (preditiva)\n", t, ch); good = bad = chk = mhn = 0; }
    else { fprintf(f, "t=%d res auto: desligada\n", t); if (g_res_low) { g_res_low = 0; res_auto_write(pid, f, t, res_step_pct(0), 0); } } }
  if (g_ra_ln) { g_ra_ms = g_ra_lsum / (double)g_ra_ln / 100000.0; g_ra_lsum = g_ra_ln = 0; }   /* (RC13) GPU clock 100 MHz */
  int n = g_bz_n; float v[128]; memcpy(v, g_bz, sizeof(float) * (size_t)n); g_bz_n = 0;
  static uint64_t it_n0, it_l0; uint64_t dn = g_it_n[1] - it_n0, dl = g_it_late[1] - it_l0; it_n0 = g_it_n[1]; it_l0 = g_it_late[1];
  if (!on || n < 10) return;   /* paused, loading or frame gen off */
  double late = dn >= 10 ? (double)dl / dn : 0.0, mean = 0;
  for (int i = 1; i < n; i++) { float x = v[i]; int j = i - 1; while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
  for (int i = 0; i < n; i++) mean += v[i]; mean /= n; double p90 = v[(int)(0.9 * (n - 1))];
  mh[0] = mh[1]; mh[1] = mh[2]; mh[2] = mean; if (mhn < 3) mhn++;
  double slope = mhn >= 3 ? (mh[2] - mh[0]) / 2.0 : 0.0, m3 = mhn >= 3 ? (mh[0] + mh[1] + mh[2]) / 3.0 : mean;
  int cur = res_step_pct(g_res_low), dnp = res_step_pct(g_res_low + 1), upp = g_res_low ? res_step_pct(g_res_low - 1) : -1;
  if (chk && mhn >= 3) {
    /* (RC13) the scene keeps its trend: what the busy would be now without the step = before + the rising slope it had (x 3 s per
     * window); and two bad windows in a row (3 s + 3 s) before going back up */
    double exp_now = m_before + (s_before > 0 ? s_before * 3.0 * chk : 0.0), got = exp_now - m3;
    if (got >= 0.6 * gain_pred) {   /* (RC21) a real gain in proportion (was 0.4 x - 0.3: t=3423 RC20 took 0.6 of a predicted 1.4 ms) */ fprintf(f, "t=%d res auto: passo confirmado (media %.1f -> %.1f ms, esperado sem o passo %.1f, previsto -%.1f)\n", t, m_before, m3, exp_now, gain_pred); chk = 0; }
    else if (chk == 1) { fprintf(f, "t=%d res auto: 1a janela sem ganho (media %.1f -> %.1f ms, esperado sem o passo %.1f), confere mais 3 s\n", t, m_before, m3, exp_now); chk = 2; mhn = 0; return; }
    else if (t - t_dn < 10) { }   /* (RC21d) no step back up within 10 s of the step down: keeps checking */
    else { chk = 0; fprintf(f, "t=%d res auto: queda nao e de resolucao (CPU), 2 janelas sem ganho (media %.1f -> %.1f ms, esperado sem o passo %.1f, previsto -%.1f)\n", t, m_before, m3, exp_now, gain_pred);
      g_res_low--; res_auto_write(pid, f, t, res_step_pct(g_res_low), 0); t_nodown = t; good = bad = 0; mhn = 0; return; } }
  /* (RC19) a skip or a low slack counts only when the game delivered its frame on time (min slack of the second > -3 ms): a skip
   * with the game late is CPU (t=77: one skip at -5.37 ms took 55 -> 50 with the GPU at p90 5.3 ms); late >= 10% counts only with
   * the GPU busy (p90 > 24 ms); and no step down whose predicted gain is under 1 ms (t=1231: gain 0.1 ms) */
  /* (RC21) skips and low slack count only with the GPU really tight: game busy p90 + our mid cost > 24 ms (RC20 t=3420, highway: one
   * skip with p90 14.0 + mid ~4.6 took 55 -> 50 for 0.6 ms; RC19 firefight t=1040: p90 22.9 + mid 4.6 = 27.5, the step that helped) */
  double midc = g_bmid_ok && g_bmid_ms > 0 ? g_bmid_ms : 0.0; int tight = p90 + midc > 24.0;
  int gpul = pul >= 1 && fol > -3.0 && tight;
  bad = (fol < 2.5 && fol > -3.0 && tight) ? bad + 1 : 0;
  /* (RC21d) a step down only with the GPU really working: game busy (mean) + our mid >= 22 ms. RC21c t=751 (city, CPU bound): p90
   * 26.1 with busy 13.6 + mid 3.1 = the p90 measured waiting, not GPU work -> 55->50->55 bumps. Logs RC19/RC20/RC21c: every step with
   * busy + mid >= 22 kept (firefight RC19 t=1040: 18.5 + 4.6). And no step back up within 10 s of a step down. */
  double midw = g_lp == &LG50 ? g_ra_ms : midc; int gwork = mean + midw >= 22.0;   /* Lossless + Guard: our whole list */
  if (!gwork && dnp > 0 && (p90 > 24.0 || gpul || bad >= 2)) { static int t_gw = -1000; if (t - t_gw >= 30) { t_gw = t; fprintf(f, "t=%d res auto: fica (p90 %.1f ms mas busy %.1f + meio %.1f < 22 ms: espera da CPU, nao trabalho da GPU)\n", t, p90, mean, midw); } }
  if (dnp > 0 && t - t_nodown >= 30 && gwork && (p90 > 31.5 || (slope > 0.5 && mean > 29.0) || (late >= 0.10 && p90 > 24.0) || gpul || bad >= 2)) {
    double r = (double)dnp / cur, gp;
    double mid = g_lp == &LG50 ? g_ra_ms : g_bmid_ok && g_bmid_ms > 0 ? g_bmid_ms : 0.0; if (mid > mean) mid = mean;   /* (RC13) Lossless + Guard: our whole list (4K output, does not shrink either) */   /* (RC12) our mid cost (fixed 4K output) does not shrink with the scene resolution */
    gp = (mean - mid) * (1.0 - r * r);
    if (gp < 1.0) { static int t_cpu = -1000; if (t - t_cpu >= 30) { t_cpu = t; fprintf(f, "t=%d res auto: lento por CPU, resolucao nao ajuda (ganho previsto %.1f ms, busy %.1f, p90 %.1f, pulos %u, folga %.2f ms, atrasados %.0f%%)\n", t, gp, mean, p90, pul, fol, late * 100.0); }
      bad = 0; }
    else {
    fprintf(f, "t=%d res auto: %d->%d (p90 %.1f ms, tendencia %+.1f ms/s, previsto %.1f)\n", t, cur, dnp, p90, slope, p90 * r * r);
    if (t - t_up < 20 && wait < 64) wait *= 2;
    m_before = m3; s_before = slope; gain_pred = gp; fprintf(f, "t=%d res auto: ganho previsto %.1f ms (busy %.1f, nosso meio %.1f ms fora da conta)\n", t, gain_pred, mean, mid);
    chk = 1; mhn = 0; good = bad = 0; g_res_low++; t_dn = t; res_auto_write(pid, f, t, dnp, 1); return; } }
  if (upp > 0) { double r = (double)upp / cur, pr = p90 * r * r;
    good = (pr < 29.5 && !gpul) ? good + 1 : 0;   /* (RC19) late (CPU) no longer holds the step up */
    if (good >= wait && t - t_dn >= 10) { fprintf(f, "t=%d res auto: %d->%d (p90 %.1f ms, tendencia %+.1f ms/s, previsto %.1f)\n", t, cur, upp, p90, slope, pr);
      g_res_low--; good = 0; t_up = t; mhn = 0; chk = 0; res_auto_write(pid, f, t, upp, 0); } }
}
static void enforce_needs(pid_t pid, FILE *f, uint64_t calls) {
  /* safety: only with the game alive and delivering frames */
  static uint64_t last_calls;
  int alive = calls != last_calls; last_calls = calls;
  if (!alive || find_game() != pid) return;
  static const uint32_t MB_RVA[2] = {0x4067792u, 0x64bbf36u};
  static const uint8_t MB_ORIG[6] = {0x8a, 0x80, 0x28, 0x05, 0x00, 0x00}, MB_PATCH[6] = {0x30, 0xc0, 0x90, 0x90, 0x90, 0x90};
  static const uint8_t RES_ORIG[18] = {0xc4, 0xe2, 0x79, 0x18, 0x05, 0x23, 0x0c, 0x99, 0x03, 0xc5, 0xf8, 0x13, 0x87, 0x90, 0x00, 0x00, 0x00, 0xc3};
  static const uint8_t RES_TAIL[13] = {0x89, 0x87, 0x90, 0x00, 0x00, 0x00, 0x89, 0x87, 0x94, 0x00, 0x00, 0x00, 0xc3};
  float fv = (g_res_auto == 1 && g_res_low && res_step_pct(g_res_low) > 0 ? res_step_pct(g_res_low) : RES_VAL[g_res_boot]) / 100.0f;   /* (RC9) dynamic step */
  uint8_t want[18]; want[0] = 0xb8; memcpy(want + 1, &fv, 4); memcpy(want + 5, RES_TAIL, 13);
  /* the scale boot3 used: native = res1440n_pct; 1440p output without native = res_1440 below 2/3, else the
   * game's (67 = original, never above) */
  if (lp_out_1080() && g_native) { fv = res1080n_pct() / 100.0f; memcpy(want + 1, &fv, 4); }   /* same rule as boot3 */
  else if (lp_out_1440() && g_native) { fv = res1440n_pct() / 100.0f; memcpy(want + 1, &fv, 4); }
  else if (lp_out_1440()) { if (res1440_pct() >= 67) memcpy(want, RES_ORIG, 18); else { fv = res1440_pct() / 100.0f; memcpy(want + 1, &fv, 4); } }
  uint8_t cur[18]; int fix_mb[2] = {0, 0}, fix_res = 0;
  static int nat = -1; if (nat < 0) nat = dev_on("/data/lpz/nativa_on"); /* test file: the scale is left alone. (RC9) res_auto file no longer used: Dynamic resolution is a menu setting */
  for (int i = 0; i < 2; i++) if (!kernel_proc_copyout(pid, BASE + MB_RVA[i], cur, 6) && !memcmp(cur, MB_ORIG, 6)) fix_mb[i] = 1;
  if (!nat && !kernel_proc_copyout(pid, BASE + 0x62eadc0u, cur, 18) && memcmp(cur, want, 18) &&
      (!memcmp(cur, RES_ORIG, 18) || (cur[0] == 0xb8 && !memcmp(cur + 5, RES_TAIL, 13)))) fix_res = 1;
  if (!fix_mb[0] && !fix_mb[1] && !fix_res) return;
  if (g_game_paused) return;   /* game suspended: leave it */
  int frozen = !kill(pid, SIGSTOP); g_self_stop = frozen;   /* the freeze is ours: copies continue */
  if (!frozen || find_game() != pid) { if (frozen) kill(pid, SIGCONT); g_self_stop = 0; return; }   /* did not freeze or the game is exiting: give up */
  /* with the game stopped, check again: write only if the bytes are still the expected ones */
  for (int i = 0; i < 2; i++) if (fix_mb[i] && (kernel_proc_copyout(pid, BASE + MB_RVA[i], cur, 6) || memcmp(cur, MB_ORIG, 6))) fix_mb[i] = 0;
  if (fix_res && (kernel_proc_copyout(pid, BASE + 0x62eadc0u, cur, 18) || !(!memcmp(cur, RES_ORIG, 18) || (cur[0] == 0xb8 && !memcmp(cur + 5, RES_TAIL, 13))))) fix_res = 0;
  for (int i = 0; i < 2; i++) if (fix_mb[i]) write_code(pid, BASE + MB_RVA[i], MB_PATCH, 6);
  if (fix_res) write_code(pid, BASE + 0x62eadc0u, want, 18);
  kill(pid, SIGCONT); g_self_stop = 0;
  if (!fix_mb[0] && !fix_mb[1] && !fix_res) return;
  g_diag.enforced++;
  fprintf(f, "outro payload mudou o que a frame gen precisa (motion blur %d %d, resolucao %d): restaurado\n", fix_mb[0], fix_mb[1], fix_res);
  if (!g_enf_warned) { g_enf_warned = 1; notify("LPZ: another mod changed the resolution or motion blur. LPZ set them back"); }
}
/* Mode switch with the game running: the routine in the game tears down (frees the memory), then allocates the size of the other mode. */
static int pipe_switch(pid_t pid, FILE *f, struct mh_state *s, uint32_t kind) {
#define SETF(field, val) do { __typeof__(s->field) _v = (val); kernel_proc_copyin(pid, &_v, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, field), sizeof _v); } while (0)
  fprintf(f, "troca de modo -> %s %d%%\n", kind == 10 ? "XRS" : kind == 9 ? "MihawkGen+Guard" : kind ? "LSFG" : "MihawkGen", kind ? LP_PIPES[kind - 1]->flow_pct : 0);
  { uint32_t tr = 0; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, disp_trip), &tr, 4);
    if (tr) { fprintf(f, "  recusada: a tela do jogo mudou, a frame gen so volta quando o jogo reabrir (0039)\n"); return 0; } }
#ifdef LPZ_G6
  g6_detach();
#endif
  /* The register-write hook keeps its data in stg, which the teardown frees: restore the GOT entry first. */
  passo_set(pid, f, 0, 0, "troca de modo");   /* (RC25d) back on the next turn if the key is on */
  rit_off(pid);
  if (g_sub_rc == 0) { sub_uninstall(pid, f); g_sub_rc = 1; g_sub_stg = 0; usleep(100000); }
  if (g_vc_dst && g_vc_have && g_ext_desc[0][0] == (uint32_t)(g_vc_dst >> 8)) { memcpy(g_ext_desc[0], g_vc_orig, sizeof g_vc_orig); fprintf(f, "  copia dos vetores: desligada para a troca (descritor do jogo de volta)\n"); }
  g_vc_carry = g_vc_fase == 2 ? g_vc_best : 0;   /* (80) the copy was clean: the next pipe starts by re-checking the same reference */
  g_vc_have = 0;
  g_vc_src = 0; g_vc_dst = 0; g_vc_mdst = 0; g_vc_reset = 1; g_vc_fase = 0;
  SETF(req_stop, 1);
  int i;
  for (i = 0; i < 60; i++) { usleep(100000); kernel_proc_copyout(pid, MH_STATE_ADDR, s, sizeof *s); if (s->stage == 9 || s->stage < 0) break; }
  if (s->stage != 9) { fprintf(f, "  desmontagem: stage=%d\n", s->stage); return 0; }
  /* every switch: veil (real frame only, no counter) and the "SWITCHING TO ..." indicator; XRS waits for the vector copy */
  g_veil = 1; g_veil_rs = 1; g_veil_sw = mono_ms(); SETF(veil, 1); g_load_ph = 0; g_load_on = 0; g_load_sw = 1; g_busy = 0; g_busy_ui = 0;
  snprintf(g_load_swt, sizeof g_load_swt, "SWITCHING TO %s", ld_engine());
  fprintf(f, "  veu ligado e bolinha de novo (%s)\n", g_load_swt);
  lsv_set(f, kind);   /* (RC21e) */
  uint64_t alloc_size = g_lsv_area ? LSV_TOTAL : kind_size(kind);
#ifdef LPZ_G6
  alloc_size = g6_alloc(kind, alloc_size);
#endif
  SETF(pipe_kind, kind); SETF(size, alloc_size); SETF(ex_order, ex_mode(kind)); g_ex4 = ex_mode(kind) == 2;   /* extrapolation: the real frame goes before the predicted one */
  SETF(after_stop, 0); SETF(rate_mode, 0); SETF(hist, 0u);
  SETF(stage, 0); SETF(req_stop, 0);
  for (i = 0; i < 60; i++) { usleep(100000); kernel_proc_copyout(pid, MH_STATE_ADDR, s, sizeof *s); if (s->stage == 3 || s->stage < 0) break; }
  fprintf(f, "  alocacao: stage=%d rc_alloc=%#x va=%#lx stg=%#lx\n", s->stage, s->rc_alloc, s->va, s->stg);
#ifdef LPZ_G6
  if (kind == 10 && alloc_size > kind_size(kind) && (s->stage == -1 || s->stage == -2)) {
    fprintf(f, "G6: retrying original XRS allocation on switch\n");
    g6_budget = 0; SETF(size, kind_size(kind)); SETF(stage, 0);
    for (i = 0; i < 60; i++) { usleep(100000); kernel_proc_copyout(pid, MH_STATE_ADDR, s, sizeof *s); if (s->stage == 3 || s->stage < 0) break; }
  }
#endif
  if ((s->stage != 3 || !s->stg) && g_lsv_area && s->stage < 0) {   /* (RC21e) the bigger Lossless area did not fit: the usual size, Guard without vectors */
    g_lsv_block = 1; lsv_set(f, kind); SETF(size, kind_size(kind)); SETF(stage, 0);
    for (i = 0; i < 60; i++) { usleep(100000); kernel_proc_copyout(pid, MH_STATE_ADDR, s, sizeof *s); if (s->stage == 3 || s->stage < 0) break; }
    fprintf(f, "  alocacao (tamanho de antes): stage=%d rc_alloc=%#x va=%#lx\n", s->stage, s->rc_alloc, s->va); }
  if (s->stage != 3 || !s->stg) return 0;
  g_stg = s->stg;
  int ok = pipe_upload(pid, f, s);
  fprintf(f, "  troca ok=%d (%.1f s da desmontagem ao envio)\n", ok, (mono_ms() - g_veil_sw) / 1000.0);
  return ok;
#undef SETF
}
int main(void) {
  g_t_boot_ms = mono_ms();
  mkdir("/data/lpz", 0777); mkdir("/data/lpz/mh", 0777);
  /* write the default XRS tune at every start */
  g_taa_key = tune_num("taa_cap", 0.0f) >= 0.5f;   /* (TEST93-TAA) lida ANTES de o tune padrao ser regravado: vale so para esta abertura do jogo */
  { float fo = -1; FILE *c = fopen("/data/lpz/config.txt", "r"); char l[160];   /* (RC9) the saved optical flow, before the tune is rewritten */
    int mgs = 0, mx = 0, lss = 0;
    if (c) { while (fgets(l, sizeof l, c)) { if (!strncmp(l, "t_fluxo=", 8)) fo = (float)atof(l + 8); if (!strncmp(l, "eng_mgs=1", 9)) mgs = 1; if (!strncmp(l, "eng_lss=1", 9)) lss = 1; if (!strncmp(l, "modo=baixalat", 13)) mx = 1; } fclose(c); }
    fo = -1;   /* (RC13) the optical flow row is the engine now: the combo never starts from the config (only "fluxo 9" by hand in tune.txt) */
    if (mgs && mx) fo = 12;
    else if (lss && mx) fo = 13;   /* (RC15) engine Lossless with XRS Sync on: the XRS engine + "fluxo 13" (sy_build_lsl) */   /* (RC14) engine MihawkGen with XRS Sync on: the XRS engine + "fluxo 12" (syncmg.h), built at the opening */
    FILE *tf = fopen("/data/lpz/tune.txt", "w"); if (tf) { fputs(LPZ_TUNE_TXT, tf); fclose(tf); } g_tune_wr++;
    if (fo >= 0) tune_put("fluxo", fo); }   /* (RC13) replaced in place: one "fluxo" line only (the old append left two and the reader took the stale one) */
  /* Another LPZ already installed the hook in this game (a second launcher still alive): exit before opening
   * the log or touching the crash marker and the settings (idea from thegl0w). */
  { pid_t gp = find_game(); uint8_t hk[5];
    if (gp > 0 && !kernel_proc_copyout(gp, HOOK, hk, 5) && memcmp(hk, ORIG, 5)) { notify("LPZ is already running. To load another version, restart the PS5"); return 1; } }
  /* The end of the previous session's log tells whether it ended normally. */
  int prev_end = -1;   /* -1 no previous log, 0 ended midway, 1 ended normally */
  /* One log: the launcher already opened LPZ_LOG.txt for this run (and kept the previous one as LPZ_LOG_prev.txt); just append.
   * (RC21d) Past 3 MB it is cut in place (lpz_logs.h). */
  lpz_log_trim();
  { FILE *o = fopen("/data/lpz/LPZ_LOG_prev.txt", "rb");
    if (o) { char tail[1024]; fseek(o, 0, SEEK_END); long sz = ftell(o); fseek(o, sz > 1000 ? sz - 1000 : 0, SEEK_SET);
      size_t n = fread(tail, 1, 1000, o); tail[n] = 0; fclose(o);
      prev_end = (strstr(tail, "jogo fechou") || strstr(tail, "jogo fechando") || strstr(tail, "devolvido")) ? 1 : 0; } }
  FILE *f = fopen("/data/lpz/LPZ_LOG.txt", "a"); if (!f) return 1;
  setvbuf(f, NULL, _IONBF, 0);
  fprintf(f, "----- frame gen (MihawkGen) -----\n");
  g_diag.prev_end = prev_end; { int lk = lpz_logs_link(); if (lk != 1) fprintf(f, "logs: %s\n", lk == 2 ? "link simbolico" : "sem link em /data/lpz/logs"); }
  if (prev_end >= 0) fprintf(f, "carga anterior: %s (log em LPZ_LOG_prev.txt)\n", prev_end ? "terminou normal" : "terminou no meio (queda, kernel panic, repouso ou console desligado)");
  ic_build(); bc_build(); fprintf(f, "icones do mundo (TEST81): montagem %s\ncaptura da bancada (TEST81): montagem %s\n", g_ic_why, g_bc_why);
  lt_build(); fprintf(f, "XRS Lite (TEST81-LITE): montagem %s\n", g_lt_ok ? g_lt_why : g_lt_why[0] ? g_lt_why : "nao montado");
  fn_build(); fprintf(f, "leve2 (TEST90 WP1/WP2): montagem %s\n", g_fn_why);
  mg_menu_add(); fprintf(f, "menu grande no MihawkGen + Guard: %s\n", g_mgm_why);   /* (RC14) */
  fprintf(f, "blur2 (TEST92): montagem %s\n", g_fn_ok ? g_b2_why : "sem o bloco 3");
#ifdef NO_LSFG
  { char why[96]; g_has_lsfg = lp_pack_load("/data/lpz/lossless.pack", why, sizeof why, 0); if (g_has_lsfg) lg_menu_add(); else g_lgm_why[0] = 0;
    snprintf(g_pack_msg, sizeof g_pack_msg, "%s%s%s", why, g_has_lsfg ? "; menu grande: " : "", g_has_lsfg ? g_lgm_why : ""); }   /* (RC13) */   /* the player's own Lossless pack */
  { FILE *cg = fopen(CB_GUARD, "r");   /* (80) the guard counts only for the same ELF: a new install clears it */
    if (cg) { char id[128] = {0}; if (!fgets(id, sizeof id, cg)) id[0] = 0; fclose(cg); remove(CB_GUARD); id[strcspn(id, "\r\n")] = 0;
      if (!strcmp(id, CB_BUILD_ID) && prev_end == 1) fprintf(f, "combo: aviso de queda ignorado (a ultima sessao terminou normal: jogo fechado)\n");   /* (RC9) closing the game before 15 s is not a crash */
      else if (!strcmp(id, CB_BUILD_ID)) { g_combo_block = 1; g_combo_crash = 1; fprintf(f, "combo: BLOQUEADO nesta sessao (a ultima sessao com o combo caiu antes de 15 s)\n"); }
      else fprintf(f, "combo: aviso de queda de outra build (%s): apagado, combo liberado\n", id); } }   /* the last combo session did not reach 15 s: combo refused until restart */
  g_cb_var_want = fx_cbvar(fluxo_open());   /* (RC12) the generator of this opening: 11 = MihawkGen */
  if (g_has_lsfg || g_cb_var_want) cb_build();   /* on top of EXI (ic_build ran above) */
  cb_menu_sync();
#endif
  settings_load(); player_id_load(); btk_apply_all();
  if (!g_ovmode_seen) g_ovmode = g_set.fps ? 1 : 0; else g_set.fps = g_ovmode == 1;
  if (!g_optc[B_FLX]) g_optc[B_FLX] = 2.0f; if (!g_optc[B_FLX2]) g_optc[B_FLX2] = 1.5f; if (!g_optc[B_SOL]) g_optc[B_SOL] = 1.5f; /* seed the per-option costs; old configs only had the FPS flag; big-menu choices (config t_<key>) override the embedded tune */
#ifdef LPZ_XRS_ONLY   /* XRS-only build: the engine is always XRS */
  g_set.modo = 8;
#endif
#ifndef LPZ_TEST_CODE   /* XRS becomes the default engine once (on update); after that the player's choice stands */
  if (access("/data/lpz/xrs_padrao", F_OK)) { if (g_set.modo == 7 || g_set.modo == 0) { g_set.modo = 8; settings_save(); }
    FILE *xp = fopen("/data/lpz/xrs_padrao", "w"); if (xp) fclose(xp); }
#else   /* each new test code starts on XRS once */
  { char seen[16] = ""; FILE *sf = fopen("/data/lpz/test_code.txt", "r"); if (sf) { if (!fgets(seen, sizeof seen, sf)) seen[0] = 0; fclose(sf); }
    if (strncmp(seen, LPZ_TEST_CODE, 4)) { g_set.modo = 8; settings_save(); sf = fopen("/data/lpz/test_code.txt", "w"); if (sf) { fputs(LPZ_TEST_CODE, sf); fclose(sf); } } }
#endif
  if (!access(MODE_GUARD, F_OK)) {                     /* the last mode setup did not reach 15 s: it crashed */
    FILE *gm = fopen(MODE_GUARD, "r"); int bad = -1; if (gm) { if (fscanf(gm, "%d", &bad) != 1) bad = -1; fclose(gm); }
    remove(MODE_GUARD);
    /* Only fall back when it was Lossless that crashed: back to the default (MihawkGen + Guard). If it was the
     * default itself (kind 9) the game was most likely just closed before 15 s: leave it. */
    g_guard_msg = bad;
#ifdef LPZ_XRS_ONLY
    if (0) {   /* XRS-only build: no other engine to fall back to */
#elif defined(LPZ_TEST_CODE)   /* test build: closing the game before 15 s on XRS is not a crash */
    if (bad != 9 && bad != 10 && g_set.modo != 7) {
#else
    if (bad != 9 && g_set.modo != 7) {
#endif
      g_set.modo = 7; g_set.fluxo = 0; g_modo_saved = g_set.modo; g_fluxo_saved = 0; settings_save();
      notify("LPZ: Lossless stopped early last time - switched back to MihawkGen");
    }
  }
  fprintf(f, "pacote do Lossless (/data/lpz/lossless.pack): %s\n", g_pack_msg);
  fprintf(f, "combo (XRS + Lossless): %s%s\n", g_combo_block ? "BLOQUEADO (a ultima sessao com o combo caiu antes de 15 s); " : "", g_has_lsfg ? g_combo_why : "sem pacote");
  if (g_combo_ok) fprintf(f, "combo: memoria: %s\n", g_combo_map);
  pid_t pid = find_game(); fprintf(f, "lpz framegen mihawk modo=%d pid=%d passes=%d kernels=%d total=%#llx\n", MODE, pid, MP_NPASSES, MP_NKERNELS, MP_OFF_TOTAL);
  if (pid < 0) { fclose(f); notify("LPZ: open the game first"); return 1; }
  uint8_t cur[5]; kernel_proc_copyout(pid, HOOK, cur, 5);
  if (memcmp(cur, ORIG, 5)) { fprintf(f, "gancho ocupado\n"); fclose(f); notify("LPZ: hook already in use"); return 1; }
  /* Output size = the game's swapchain: CSettingsManager::ApplySettings copies it to these globals before
   * video starts. With boot3's 1440p/1080p output the pipes of that size are used (1440p support by thegl0w). */
  { uint32_t ow = 0, oh = 0;
    if (kernel_proc_copyout(pid, BASE + 0xe7bba84, &ow, 4) || kernel_proc_copyout(pid, BASE + 0xe7bba88, &oh, 4)) ow = oh = 0;
    fprintf(f, "saida do jogo (swapchain): %ux%u\n", ow, oh);
    uint32_t mt0[2] = {0, 0};   /* Without the native mode table the game's display buffers are 4K (3840x2160) even when the swapchain says
 * 2560x1440: use the 4K pipes. */
    int nat0 = !kernel_proc_copyout(pid, BASE + 0x9aaacc0, mt0, 8) && mt0[0] == ow && mt0[1] == oh;
    uint8_t fmt0 = 0; kernel_proc_copyout(pid, MH_FMT_ADDR, &fmt0, 1);
    /* HDR (format 24): even with the native table the game draws the display buffers at 4K: use the 4K pipes. */
    if (nat0 && fmt0 == 24 && ((ow == 2560 && oh == 1440) || (ow == 1920 && oh == 1080))) {   /* any TV: in HDR the game draws 4K */
      fprintf(f, "saida %ux%u nativa em HDR: buffers de tela 4K, pipes de 4K\n", ow, oh); nat0 = 0; mt0[0] = mt0[1] = 0; }
    else if (((ow == 2560 && oh == 1440) || (ow == 1920 && oh == 1080)) && !nat0)
      fprintf(f, "saida %ux%u sem a tabela de modos nativa (%ux%u): buffers de tela 4K, pipes de 4K\n", ow, oh, mt0[0], mt0[1]);
    if (((ow == 2560 && oh == 1440) || (ow == 1920 && oh == 1080)) && nat0) {   /* same for 1920x1080 */
      int r = (int)oh;
      lp_set_output(ow, oh); g_out_res = r; fprintf(f, "saida %dp: pipes de %ux%u; motion blur desligado\n", r, ow, oh);
      if (g_has_lsfg) {   /* Lossless + Guard: the pack section for this output */
        char why[96]; g_has_lsfg = lp_pack_load("/data/lpz/lossless.pack", why, sizeof why, (uint32_t)r); snprintf(g_pack_msg, sizeof g_pack_msg, "%s", why);
        fprintf(f, "pacote do Lossless para %dp: %s\n", r, g_pack_msg);
        if (g_has_lsfg) { lg_menu_add(); fprintf(f, "menu grande no Lossless + Guard (%dp): %s\n", r, g_lgm_why); } }   /* (RC14) the reloaded pack had only the old menu */
      fprintf(f, "menu grande no MihawkGen + Guard (%dp): %s\n", r, g_mgm_why);
      if (g_ex_src != &EX) {   /* (RC2) XRS of this size: EXI/EXB again from its pipe; icons, bench capture, Lite and combo stay at 4K */
        ic_build(); bc_build(); lt_build(); fn_build();
        cb_fail("combo only at 4K output (RC2)"); g_combo_built = 1; EXL.npasses = 0;
        fprintf(f, "XRS %dp: pipe %ux%u proprio (%u passes); icones/bancada/Lite/combo: so em 4K; leve2: %s; blur2: %s\n", r, ow, oh, EXB.npasses, g_fn_why, g_fn_ok ? g_b2_why : "sem o bloco 3");
#ifdef NO_LSFG
        cb_menu_sync();
#endif
      }
      if (!lp_out_ok(want_kind())) {   /* saved mode has no pipe at this output: run MihawkGen + Guard */
        fprintf(f, "modo %d sem pipe %dp: fica o MihawkGen + Guard nesta sessao\n", g_set.modo, r); g_set.modo = 7; }
      uint32_t mt[2] = {0, 0};   /* native boot3: the {3840,2160} constant of the video mode table became the output size */
      g_native = !kernel_proc_copyout(pid, BASE + 0x9aaacc0, mt, 8) && mt[0] == ow && mt[1] == oh;
      fprintf(f, "tabela de modos de video: %ux%u (%s)\n", mt[0], mt[1], g_native ? "nativo: HUD e pos do tamanho da saida" : "tela 4K: HUD e pos em 4K");
      if (g_native) fprintf(f, "nativo: mapa a 60 desligado (mapa grande piscava) e minimapa a 30 (o N+1 no gerado)\n");   /* (RC5) */
      int np = r == 1080 ? res1080n_pct() : res1440n_pct();
      if (g_native) fprintf(f, "escala da cena (%dp nativo): %d%% = %ux%u\n", r, np, ow * np / 100, oh * np / 100);
    } }
  /* This notice goes out ~10 s after start, during the loading screens. */
  notify("LPZ: loading 60 FPS... it turns on when the game finishes loading");
  struct mh_state s; memset(&s, 0, sizeof s);
  s.fn_dmsize  = sym(pid, "libkernel.sprx", "sceKernelGetDirectMemorySize");
  s.fn_alloc   = sym(pid, "libkernel.sprx", "sceKernelAllocateDirectMemory");
  s.fn_map     = sym(pid, "libkernel.sprx", "sceKernelMapDirectMemory");
  s.fn_munmap  = sym(pid, "libkernel.sprx", "sceKernelMunmap");
  s.fn_release = sym(pid, "libkernel.sprx", "sceKernelReleaseDirectMemory");
  s.fn_submit  = sym(pid, "libSceAgcDriver.sprx", "sceAgcDriverSubmitDcb");
  s.fn_setflip = kernel_proc_getlong(pid, BASE + 0xa3eb6c0);
  memset(s.stk, 128, sizeof s.stk); s.warp_pct = 0;   /* stick centred until the first read; (RC18) warp strength 0 = what was approved (test console: warp_pct 0) */
  s.pipe_kind = want_kind(); s.size = kind_size(s.pipe_kind); s.mode = MODE; s.ex_order = s.pipe_kind == 10 && !dev_on("/data/lpz/ex_sem_ordem");   /* test: file ex_sem_ordem selects the old order for the EX pipe */
  fprintf(f, "extrapolacao: ordem real-primeiro=%d\n", s.ex_order);
  /* indirect list: if the last session with it crashed (marker still there), turn it off */
  if (g_ib && !access("/data/lpz/ib_em_teste", F_OK)) { g_ib = 0; settings_save(); fprintf(f, "lista por ponteiro: sessao anterior caiu, desligada\n"); }
  if (g_ib) { FILE *m = fopen("/data/lpz/ib_em_teste", "w"); if (m) fclose(m); } else remove("/data/lpz/ib_em_teste");
  s.use_ib = g_ib; s.margin = 128; s.use_grow = 1;
  fprintf(f, "lista por ponteiro (IB)=%d\n", g_ib);
  if (tune_num("taa_cap", 0.0f) >= 0.5f) g_taa_key = 1;   /* (TEST93-TAA) ultima leitura da chave: daqui em diante nao e mais lida */
  if (g_taa_key) fprintf(f, "taa_cap=1: medicao do upscaler do jogo ARMADA nesta sessao (nada instalado ate o arquivo /data/lpz/capturar_taa)\n");
  s.fn_mmap = sym(pid, "libkernel.sprx", "mmap");
  s.fn_wait = sym(pid, "libSceAgcDriver.sprx", "sceAgcDriverWaitUntilSafeForRendering");
  s.fn_fliprate = MODE == 2 ? sym(pid, "libSceVideoOut.sprx", "sceVideoOutSetFlipRate") : 0;
  s.fn_flipstatus = sym(pid, "libSceVideoOut.sprx", "sceVideoOutGetFlipStatus");
  s.fn_vblank = sym(pid, "libSceVideoOut.sprx", "sceVideoOutGetVblankStatus");   /* real display refresh rate */
  s.fn_usleep = sym(pid, "libkernel.sprx", "sceKernelUsleep");
  s.fila_max = g_set.fila; s.fg_on = g_set.fg; s.veil = 1;
  s.mask_c1 = COMBOS[g_set.c_menu].mask; s.mask_c2 = COMBOS[g_set.c_fg].mask;
  disp_settle(pid, f);
  for (int i = 0; i < 2; i++) g_game[i] = kernel_proc_getlong(pid, BASE + 0xE3BEE20 + i * 32);
  g_disp0_ok = disp_read(pid, &g_disp0) && g_disp0.b0 == g_game[0] && g_disp0.b1 == g_game[1];
  if (!g_disp0_ok) fprintf(f, "tela do jogo mudou durante a leitura: a rotina nao confere a tela nesta sessao\n");
  uint32_t gst[10]; kernel_proc_copyout(pid, BASE + 0xE7C6F80, gst, sizeof gst);
  g_gen = *(uint64_t *)&gst[2]; s.gen_idx = (int32_t)gst[1];
  fprintf(f, "3o buffer: estado=%u indice=%u va=%#lx; buffers nossos=%u (4o: indice %u, va %#lx)\n", gst[0], gst[1], g_gen,
          (gst[9] & 2) ? 2 : 1, (gst[9] & 2) ? gst[1] + 1 : 0, (gst[9] & 2) ? g_gen + 0x2000000 : 0);
  { uint32_t mt = 0; kernel_proc_copyout(pid, BASE + 0xE7C6F80 + 0x60, &mt, 4);
    fprintf(f, "3o buffer: memoria tipo %u%s\n", mt, mt == 12 ? " (HDR)" : mt == 11 ? " (SDR)" : " (rotina antiga)");
    uint32_t rr[2] = {0}; kernel_proc_copyout(pid, BASE + 0xE7C6F80 + 0x64, rr, sizeof rr);
    if (rr[0]) fprintf(f, "3o buffer: o jogo registrou a tela de novo %u vez(es) (ultimo formato %u): o 3o buffer entrou de novo\n", rr[0], rr[1]); }
  { uint32_t ax[2] = {0}; kernel_proc_copyout(pid, BASE + 0xE7C6F80 + 0x28, ax, sizeof ax);
    fprintf(f, "2a saida de video do jogo: %s; entrada dela na tabela: %s\n", ax[1] ? "LIGADA" : "desligada",
            ax[0] == 2 ? "devolvida" : ax[0] == 1 ? "guardada, NAO devolvida" : "rotina antiga (sem 0037)"); }
  /* Clear notices: state 0 = boot3 missed the game start; state >3 = another tool wrote to this memory. */
  if (gst[0] != 2 || !g_gen) {
    fprintf(f, "3o buffer ausente: estado=%#x\n", gst[0]); fclose(f);
    if (gst[0] == 0) notify("LPZ: 60 FPS off - LPZ must be loaded before the game. Close the game and open it again");
    else if (gst[0] > 3) notify("LPZ: 60 FPS off - another mod uses the memory LPZ needs. The game runs at 30 FPS");
    else notify("LPZ: 60 FPS couldn't start. Close the game and open it again");
    return 1; }
  /* Time floor per game frame in rdtsc (the game runs at 30 FPS = 33 ms). */
  if (!g_tsc_mhz) { uint64_t a0 = rd_tsc(); usleep(200000); g_tsc_mhz = (rd_tsc() - a0) / 200000.0; }
  /* 32.5 ms: with a 60 FPS patch active the game would deliver every 28-31 ms and run too fast. */
  g_min_ticks = s.fn_usleep && !dev_on("/data/lpz/sem_piso") ? (uint64_t)(32.5 * 1000.0 * g_tsc_mhz) : 0;   /* enabled by ov_update */
  fprintf(f, "piso por quadro do jogo: %s (relogio %.1f MHz)\n", g_min_ticks ? "32,5 ms com a frame gen gerando" : "desligado (/data/lpz/sem_piso)", g_tsc_mhz);
  /* Extra frame: only with the 4th buffer. Display balance in units of one refresh (16.67 ms). */
  s.gen_idx2 = -1;
  if (gst[9] & 2) {   /* option bit 1: boot3 registered the 4th buffer */
    /* Off by default: with the GPU at its limit, running the network twice delays the game.
     * To test: create /data/lpz/quadro_extra */
    g_gen2 = g_gen + 0x2000000; s.gen_idx2 = (int32_t)gst[1] + 1; s.dbl_on = dev_on("/data/lpz/quadro_extra");
    s.dbl_ticks = (uint64_t)(16.6667 * 1000.0 * g_tsc_mhz);
    fprintf(f, "quadro extra: ligado (relogio %.1f MHz, conta corrente da tela)\n", g_tsc_mhz);
  }
  s.ex_order = ex_mode(s.pipe_kind); g_ex4 = s.ex_order == 2;
#ifdef LPZ_G6
  g6_enabled = !access(G6_ENABLE, F_OK);
  g6_budget = g_network && g_disp0_ok && g6_reserved(pid);
  s.size = g6_alloc(s.pipe_kind, s.size);
  fprintf(f, "G6: setting=%d verified budget=%d\n", g6_enabled, g6_budget);
#endif
  fprintf(f, "extrapolacao: %s\n", s.ex_order == 2 ? "real primeiro, previsto alternando 3o/4o buffer (sem esperar a tela)" : s.ex_order ? "real primeiro, 1 buffer (espera a tela)" : "desligada");
  if (!s.fn_dmsize || !s.fn_alloc || !s.fn_map || !s.fn_munmap || !s.fn_release || !s.fn_submit || !s.fn_setflip || !s.fn_mmap || !s.fn_wait || !g_game[0] || !g_game[1]) {
    fclose(f); notify("LPZ: 60 FPS couldn't start. Restart the game to try again"); return 1;
  }
  { const char *vc = vi_hard_conflict();   /* VI-Patch has priority */
    if (vc) { fprintf(f, "VI-Patch \"%s\" ligado: usa a mesma memoria do LPZ; nada injetado\n", vc); fclose(f);
      { char m[160]; snprintf(m, sizeof m, "LPZ: 60 FPS off - turn off the VI-Patch option \"%s\" to use LPZ", vc); notify(m); } return 1; }
    static uint8_t st0[0xF00]; int stbusy = 0;   /* the state page must be zeroed or ours */
    if (kernel_proc_copyout(pid, MH_STATE_ADDR, st0, sizeof st0)) { fprintf(f, "estado ilegivel\n"); fclose(f); return 1; }
    if (*(uint64_t *)st0 != MH_MAGIC) for (size_t i = 0; i < sizeof st0; i++) stbusy |= st0[i];
    if (stbusy) { fprintf(f, "area do estado (%#llx) em uso por outro patch\n", (unsigned long long)MH_STATE_ADDR); fclose(f);
      notify("LPZ: 60 FPS off - another mod uses the memory LPZ needs. The game runs at 30 FPS"); return 1; } }
  if (s.pipe_kind == 8u && g_disp0_ok && g_disp0.fmt == 24) { int h0 = g_hdr_now; g_hdr_now = 1; lsv_set(f, 8u); g_hdr_now = h0; if (g_lsv_area) s.size = LSV_TOTAL; }   /* (RC21e) the session opens in Lossless, in HDR */
  /* build everything before touching the game */
  if (kernel_proc_copyin(pid, &s, MH_STATE_ADDR, sizeof s)) { fprintf(f, "falha estado\n"); fclose(f); return 1; }
  _Static_assert(sizeof BLOB <= MH_BLOB_MAX && MH_BLOB_MAX <= EH_BLOB_MAX, "rotina grande demais");
  { uint64_t ehb = eh_cave_base(pid, f);   /* same layout as boot3: 3rd-buffer routine at +0, FOV at +0x300; the blob in the PAD_VA padding */
    for (int t = 0; !ehb && t < EH_TRIES && !game_gone(pid); t++) { usleep(50000); ehb = eh_cave_base(pid, f); }   /* (RC25) */
    if (!ehb || eh_make_exec(pid, ehb, EH_TRIES, f)) { fprintf(f, "area de codigo no .eh_frame indisponivel; nada injetado\n"); return start_fail(pid, f); }
    if (pad_prepare(pid, BLOB, sizeof BLOB, f)) { fprintf(f, "area do blob indisponivel; nada injetado\n"); return start_fail(pid, f); }
    g_blob_addr = PAD_VA; fprintf(f, "blob em %#lx (enchimento do segmento RO, v1.4.0)\n", g_blob_addr);
    { uint8_t fc[4] = {0}; kernel_proc_copyout(pid, ehb + EH_FOV_OFF, fc, 4);   /* has boot3 already installed the FOV routine? */
      if (fc[0] == FOV_CODE[0] && fc[1] == FOV_CODE[1]) g_fov_at = ehb + EH_FOV_OFF;
      fprintf(f, "fov do XRS: %s\n", g_fov_at ? "rotina presente" : "sem a rotina (fov desligado)"); } }
  int rc = eh_write(pid, MH_BLOB_ADDR, BLOB, sizeof BLOB);   /* the area stays executable */
  uint8_t chk[16]; kernel_proc_copyout(pid, MH_BLOB_ADDR, chk, 16);
  if (rc || memcmp(chk, BLOB, 16)) { fprintf(f, "falha blob\n"); return start_fail(pid, f); }
  uint64_t magic = MH_MAGIC; kernel_proc_copyin(pid, &magic, MH_STATE_ADDR, 8);
  int32_t rel = (int32_t)(MH_BLOB_ADDR - (HOOK + 5));
  uint8_t mine[5] = {0xe8}; memcpy(mine + 1, &rel, 4);
  rc = write_code(pid, HOOK, mine, 5); fprintf(f, "gancho rc=%d\n", rc);
  /* Pad hook: replaces the scePadReadState pointer in the game's GOT. */
  uint64_t pad_orig = kernel_proc_getlong(pid, MH_PAD_GOT), pad_mine = MH_BLOB_ADDR + BLOB_PAD_OFF;
  int pad_rc = -1;
  if (pad_orig && pad_orig != pad_mine) {
    kernel_proc_copyin(pid, &pad_orig, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fn_padread), 8);
    pad_rc = write_code(pid, MH_PAD_GOT, &pad_mine, 8);
  }
  fprintf(f, "controle: scePadReadState=%#lx gancho rc=%d\n", pad_orig, pad_rc); g_diag.pad_rc = pad_rc;
  /* 60 FPS in menus and cutscenes: the game's 30 Hz request goes through the blob. Only replaced if the GOT
   * really points at the system function (another mod may have changed it first). */
  uint64_t rate_orig = kernel_proc_getlong(pid, MH_RATE_GOT), rate_mine = MH_BLOB_ADDR + BLOB_RATE_OFF;
  int rate_rc = -1;
  if (rate_orig && rate_orig == s.fn_fliprate) {
    kernel_proc_copyin(pid, &rate_orig, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fn_rate_game), 8);
    rate_rc = write_code(pid, MH_RATE_GOT, &rate_mine, 8);
  }
  fprintf(f, "taxa do jogo: sceVideoOutSetFlipRate=%#lx (sistema %#lx) gancho rc=%d\n", rate_orig, s.fn_fliprate, rate_rc); g_diag.rate_rc = rate_rc;
  if (rate_rc == 0) { uint32_t one = 1; kernel_proc_copyin(pid, &one, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, rate_hooked), 4); }
  if (pad_rc != 0) { char ip[32], m[160];   /* without the pad hook the menu cannot open: point the player at the web page */
    if (web_ip(ip, sizeof ip)) snprintf(m, sizeof m, "LPZ: controller shortcut not available here. Change settings at http://%s:%d", ip, WEB_PORT);
    else snprintf(m, sizeof m, "LPZ: controller shortcut not available on this console");
    notify(m); }
#define RD() kernel_proc_copyout(pid, MH_STATE_ADDR, &s, sizeof s)
#define SETI(field, val) do { int32_t _v = (val); kernel_proc_copyin(pid, &_v, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, field), 4); } while (0)
  int i;
  for (i = 0; i < 50; i++) { usleep(100000); RD(); if (s.stage == 3 || s.stage < 0) break; }
#ifdef LPZ_G6
  if (s.pipe_kind == 10 && s.size > kind_size(10) && (s.stage == -1 || s.stage == -2)) {
    fprintf(f, "G6: retrying original XRS allocation at startup\n");
    g6_budget = 0;
    uint64_t original = kind_size(10);
    if (!kernel_proc_copyin(pid, &original, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, size), sizeof original)) {
      SETI(stage, 0);
      for (i = 0; i < 50; i++) { usleep(100000); RD(); if (s.stage == 3 || s.stage < 0) break; }
    }
  }
#endif
  if (s.stage < 0 && g_lsv_area) {   /* (RC21e) the bigger Lossless area did not fit at the start: the usual size, Guard without vectors */
    uint64_t z = kind_size(s.pipe_kind); int32_t z0 = 0; g_lsv_block = 1; lsv_set(f, s.pipe_kind);
    kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, size), sizeof s.size); kernel_proc_copyin(pid, &z0, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, stage), sizeof s.stage);
    for (i = 0; i < 50; i++) { usleep(100000); RD(); if (s.stage == 3 || s.stage < 0) break; } }
  fprintf(f, "alocacao: stage=%d fmt=%d rc_alloc=%#x rc_map=%#x va=%#lx stg=%#lx\n", s.stage, s.fmt, s.rc_alloc, s.rc_map, s.va, s.stg);
  g_disp_fmt = s.fmt == 24 ? 50u : 56u;
  g_hdr = s.fmt == 24; g_hdr_now = g_hdr; g_hdr_novec = g_hdr;
  { int reg = -1; FILE *tr = fopen("/data/lpz/tela_reg", "r"); if (tr) { if (fscanf(tr, "%d", &reg) != 1) reg = -1; fclose(tr); }
    FILE *th = fopen("/data/lpz/tela_hdr", "w"); if (th) { fprintf(th, "%d %d\n", g_hdr, reg); fclose(th); } } /* HDR seen + console setting, saved for boot3 to read at the next start */
  if (g_hdr && access("/data/lpz/hdr_avisado", F_OK)) {   /* once per console */
    FILE *ha = fopen("/data/lpz/hdr_avisado", "w"); if (ha) fclose(ha);
    }
     /* HDR: the display buffers (the game's and ours) are 2:10:10:10 words, in PQ */
  if (g_hdr) { fprintf(f, "HDR: buffers de tela de 10 bits (formato 24), descritores como 2_10_10_10; Guard %s\n", g_hdr_guard ? "ligado" : "parado (hdr_guard=0)");
  }
  if (g_hdr) { apply_live(pid); ui_push(pid); }   /* the Guard switches apply before the pipe is set up */
  g_stg = s.stg;
  if (s.stage == 3 && g_stg) {   /* staging-area test: 64 bytes there and back */
    uint8_t t1[64], t2[64]; for (int j = 0; j < 64; j++) t1[j] = (uint8_t)(j * 7 + 1);
    int r1 = kernel_proc_copyin(pid, t1, g_stg, 64), r2 = kernel_proc_copyout(pid, g_stg, t2, 64);
    fprintf(f, "teste passagem: copyin=%d copyout=%d igual=%d\n", r1, r2, !memcmp(t1, t2, 64));
    if (r1 || r2 || memcmp(t1, t2, 64)) g_stg = 0;
  }
  if (g_guard_msg != -2) fprintf(f, "protecao: a montagem do tipo %d caiu na sessao anterior; voltando para o modo %d\n", g_guard_msg, g_set.modo);
  guard_set(s.pipe_kind);
  rapido_tick(f, 0);   /* (79) before the first upload: short search + LEVE list at boot */
#ifdef LPZ_XRS_ONLY   /* XRS-only build, SDR only: in HDR frame generation stays off */
  if (g_hdr_now) { fprintf(f, "XRS so em SDR: jogo em HDR, frame gen desligada\n"); remove("/data/lpz/modo_em_teste"); notify("LPZ Framegen: XRS needs SDR - turn off HDR for 60 FPS"); }
  int ok = s.stage == 3 && g_stg && !g_hdr_now ? pipe_upload(pid, f, &s) : 0;
#else
  int ok = s.stage == 3 && g_stg ? pipe_upload(pid, f, &s) : 0;
#endif
  if (!ok && g_combo_boot && s.stage == 3 && g_stg) {   /* (80) the combo opened directly and failed: XRS alone, combo blocked until restart */
    g_combo_block = 1; g_combo_boot = 0; remove(CB_GUARD); cb_menu_sync(); fprintf(f, "combo: abertura direta falhou, tentando o XRS sozinho (combo bloqueado ate reiniciar)\n");
    notify("LPZ: Lossless optical flow didn't work - back to XRS"); ok = pipe_upload(pid, f, &s); }
  if (ok && MODE == 1) {
    uint32_t mark = 0;
    uint32_t prog = 0, lastprog = 0;
    for (i = 0; i < 60; i++) {
      usleep(100000); RD(); if (s.stage < 0) break;
      kernel_proc_copyout(pid, g_va + MP_OFF_MARK, &prog, 4);
      if (prog != lastprog) { fprintf(f, "  t=%d00ms etapa concluida=%#x (passe %d)\n", i + 1, prog, (int)prog - 0x1001); lastprog = prog; }
      kernel_proc_copyout(pid, g_va + MP_OFF_MARK + 64, &mark, 4); if (mark == MH_DONE_VALUE) break;
    }
    fprintf(f, "foto: stage=%d rc_submit=%#x marcador=%#x apos %d00 ms\n", s.stage, s.rc_submit, mark, i + 1);
    if (mark == MH_DONE_VALUE) {
      dump(pid, img_addr(MP_IMG_SNAP0), 960 * 540 * 4, "/data/lpz/mh/entrada0.rgba");
      dump(pid, img_addr(MP_IMG_SNAP1), 960 * 540 * 4, "/data/lpz/mh/entrada1.rgba");
      int fin = 0; for (int q = 0; q < MP_NPASSES; q++) if (MP_PASSES[q].mode == 0) fin = q;
      int last_flow = MP_PASSES[fin].img[2], last_mask = MP_PASSES[fin].img[3];
      dump(pid, img_addr(last_flow), MP_IMAGES[last_flow].w * MP_IMAGES[last_flow].h * 8, "/data/lpz/mh/fluxo.rgba16f");
      dump(pid, img_addr(last_mask), MP_IMAGES[last_mask].w * MP_IMAGES[last_mask].h * 8, "/data/lpz/mh/mascara.rgba16f");
      /* generated frame: 3840x2160 -> 1920x1080 (every other pixel) */
      uint8_t *big = malloc(0x1fe0000); uint32_t *half = malloc(1920 * 1080 * 4);
      if (big && half && !kernel_proc_copyout(pid, g_gen, big, 0x1fe0000)) {
        for (int y = 0; y < 1080; y++) for (int x = 0; x < 1920; x++) {
          uint32_t sx = x * 2, sy = y * 2;
          size_t local = ((sy << 4) & 0x70u) ^ ((sy << 5) & 0xf00u) ^ ((sy << 9) & 0x1000u) ^ ((sy << 8) & 0x4000u) ^
                         ((sx << 2) & 0x0cu) ^ ((sx << 5) & 0x380u) ^ ((sx << 4) & 0x400u) ^ ((sx << 6) & 0x800u) ^ ((sx << 9) & 0xa000u);
          size_t off = ((size_t)(sy / 128) * 30 + sx / 128) * 0x10000 + local;
          half[y * 1920 + x] = *(uint32_t *)(big + off);
        }
        FILE *o = fopen("/data/lpz/mh/gerado.rgba", "wb"); if (o) { fwrite(half, 4, 1920 * 1080, o); fclose(o); }
      }
      fprintf(f, "arquivos salvos (fluxo %dx%d)\n", MP_IMAGES[last_flow].w, MP_IMAGES[last_flow].h);
    }
  } else if (ok && MODE == 2) {
#ifdef AUTO
    g_web_pid = pid; web_open();
    /* "60 FPS ON" is shown when the loading veil lifts (veil_tick) */
#else
    notify("LPZ: MihawkGen ON for 30 s");
#endif
    uint64_t lc = 0, lg = 0;
#ifdef AUTO
    /* Automatic mode: on until the game closes (the game exiting frees everything). */
    int t_switch = 0, t_vg_on = 0, trip_told = 0, rest_stop = 0, rest_held = 0, rest_q = 0, pw_told = 0; uint64_t gen_switch = 0;
    /* Rest mode: when the console starts to suspend, stop frame generation and release what we hold in the game before it freezes. */
    lpz_power_open(f);
    for (int t = 0; ; t++) {
      if (!trip_told && g_gone_pid != pid && !g_game_paused) {
        uint32_t tr = 0; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, disp_trip), &tr, 4);
#ifdef LPZ_G6
        if (tr) g6_detach();
#endif
        if (tr) { trip_told = 1; fprintf(f, "t=%d a tela do jogo mudou (buffers/HDR-SDR/reset): frame gen parada ate o jogo reabrir\n", t); fflush(f);
          notify("LPZ: 60 FPS paused (display mode changed). Restart the game to turn it back on"); } }
      /* With the game suspended (rest mode) the injector stays quiet: port 7979 closed, no disk writes,
       * checking the game's state once a second instead of 100 times. */
      if (g_game_paused && g_gone_pid != pid) {
        if (g_web >= 0) { web_close(); fprintf(f, "t=%d repouso: porta 7979 fechada ate o jogo voltar\n", t); }
        sleep(1); int st = game_state(pid);
        if (st == 2) g_gone_pid = pid; else if (st == 1) continue; else g_game_paused = 0;
      }
      if (g_web < 0 && t % 2 == 0 && !g_game_paused) web_open();       /* the launcher releases the port when it starts the injector */
      for (int q = 0; q < 100; q++) {                /* pad: 100 reads per second */
        if (g_web >= 0) web_poll(10); else usleep(10000);   /* wait while serving the web page */
        if (g_gone_pid == pid) break;                 /* the game is closing: do not touch it any more */
        /* The console is about to enter rest mode (first notice, ~130 ms before the game freezes): pause our lists
         * on the GPU and wait; on wake (game running and system normal again) resume without restarting the game. */
        if ((q & 1) == 0 && !g_game_paused) { int pw = lpz_power_ok();
          if (!pw && !rest_held) {
#ifdef LPZ_G6
            g6_set_output(0, 0);
            g6_resume = 1;
#endif
            rest_held = 1; rest_q = 0; SETI(rest_hold, 1); g_diag.pauses++; fprintf(f, "t=%d o PS5 vai entrar em repouso: frame gen em pausa (sem listas na GPU)\n", t); fflush(f); }
          else if (pw && rest_held) { rest_held = 0; SETI(rest_hold, 0); fprintf(f, "t=%d o PS5 acordou: frame gen de volta\n", t); } }
        if (g_pw_off && !pw_told) { pw_told = 1; fprintf(f, "t=%d repouso: sinal do sistema diferente neste console (info=%#llx status=%#llx): aviso de repouso desligado (0073)\n", t, (unsigned long long)g_pw_last[0], (unsigned long long)g_pw_last[1]); }
        if (rest_held) { if (!g_game_paused && game_state(pid) == 1 && !g_self_stop) g_game_paused = 1; if (g_game_paused) break;
          if (++rest_q >= 300) {   /* 3 s and the game did not freeze: false alarm; ignore those bits and resume */
            uint64_t ib = lpz_power_false_alarm(); rest_held = 0; SETI(rest_hold, 0);
            fprintf(f, "t=%d aviso de repouso falso (o jogo seguiu rodando 3 s): bits %#llx ignorados (info=%#llx status=%#llx), frame gen de volta (0073)\n",
                    t, (unsigned long long)ib, (unsigned long long)g_pw_last[0], (unsigned long long)g_pw_last[1]); fflush(f); }
          continue; }   /* paused: no menu, no GPU measurements until wake */
        if (g_game_paused) {                          /* stopped/suspended (rest mode): only check the state, touch nothing */
          int st = game_state(pid); if (st == 2) { g_gone_pid = pid; break; } if (st == 1) continue; g_game_paused = 0; }
        uint32_t pb[3] = {0, 0, 0}; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, pad_buttons), pb, 12);
        uint32_t b = pb[0]; g_taps = pb[2];
        if (g_menu_open) {   /* menu: the left stick acts as the d-pad (with a dead zone) */
          static uint32_t sb; uint8_t st[4] = {128, 128, 128, 128}; kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, pad_sticks), st, 4);
          int lx = st[0] - 128, ly = st[1] - 128; uint32_t nb = 0;
          if (ly < -(sb & BT_UP ? 40 : 64)) nb |= BT_UP; else if (ly > (sb & BT_DOWN ? 40 : 64)) nb |= BT_DOWN;
          if (lx < -(sb & BT_LEFT ? 40 : 64)) nb |= BT_LEFT; else if (lx > (sb & BT_RIGHT ? 40 : 64)) nb |= BT_RIGHT;
          if ((ly < -40 || ly > 40) && (lx > -40 && lx < 40)) nb &= ~(BT_LEFT | BT_RIGHT);   /* weak diagonal: keep the major axis */
          if ((lx < -40 || lx > 40) && (ly > -40 && ly < 40)) nb &= ~(BT_UP | BT_DOWN);
          sb = nb; b |= nb;
        }   /* pad_or: what was pressed since the last read */
        if (pb[2]) { uint32_t z = 0; kernel_proc_copyin(pid, &z, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, pad_or), 4); }
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        menu_tick(pid, b, (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, f);
#ifdef LPZ_G6
        /* not under the loading veil: the first subtitle layer must not reach the GPU while XRS is still loading */
        if (s.stage == 5 && !s.req_stop && !s.disp_trip && !s.rest_hold && g_gone_pid != pid && !g_veil)
          g6_tick(pid, f, (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
#endif
        menu_present(pid, f, &s, (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        big_present(pid, f, (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);   /* big menu */
        ovl_present(pid, f, (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);   /* Summary/Debug counter */
        warp_cal_tick(pid, &s, (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        if (s.stage == 5 && s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES && (q & 1) == 0) gpu_time_sample(pid, &s);
        if (s.stage == 5) { sync_sample(pid); volta_fast(pid); sub_meas_fast(pid); if (s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES) gpu_fila_fast(pid, &s); }
      }
      if (s.stage == 5 && s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES) medir_tempo(pid, &s, f);
      if (t % 5 == 4 && !g_game_paused) { fflush(f); fsync(fileno(f)); } /* flush to disk every 5 s so the last lines survive a panic; no disk writes while the game is suspended */
      if (g_gone_pid == pid) { fprintf(f, "t=%d jogo fechando: parei de tocar na memoria dele, gerados=%lu\n", t, s.gen_frames);
#ifdef G6_EMBEDDED
        g6_shutdown();
#endif
        fclose(f); return 0; }
      if (rest_stop) { web_close(); g_rest_stop = 1;
        remove(MODE_GUARD); remove("/data/lpz/ib_em_teste");   /* not a crash: the guard does not switch modes next time */
        fprintf(f, "t=%d o PS5 comecou a entrar em repouso: desligando a frame gen antes da suspensao\n", t); fflush(f); break; }
      { /* game stopped/suspended (rest mode): pause everything until it runs again */
        static int was_paused; static uint64_t calls0; static int t_calls = -1, still_logged;
        if (g_game_paused != was_paused) { was_paused = g_game_paused; if (g_game_paused) g_diag.pauses++;
          fprintf(f, "t=%d jogo %s (stat=%d flag=%#lx)\n", t, g_game_paused ? "parado/suspenso: pausei, sem tocar na memoria dele" : "rodando de novo: voltei", g_last_stat, g_last_flag);
          t_calls = -1; }
        if (g_game_paused) continue;
        if (s.calls != calls0 || t_calls < 0) { calls0 = s.calls; t_calls = t; still_logged = 0; }
        else if (t - t_calls >= 3 && !still_logged) { still_logged = 1; game_state(pid);
          fprintf(f, "t=%d jogo sem trocar quadros ha %d s (stat=%d flag=%#lx)\n", t, t - t_calls, g_last_stat, g_last_flag); } }
      if (t % 10 == 9) gpu_time_report(f);
      { static uint32_t last_held; if (s.game_rate_held != last_held && t % 10 == 0) {
          fprintf(f, "t=%d o jogo pediu 30 Hz (menu/cutscene): segurado em 60 Hz (%u de %u pedidos, ultimo=%d)\n", t, s.game_rate_held, s.game_rate_calls, s.game_rate_last);
          last_held = s.game_rate_held; } }
      { static uint32_t last_fast; if (s.fast_n != last_fast && t % 10 == 0) {
          fprintf(f, "t=%d piso de 32,5 ms: segurou o jogo %u ms no total (ele ia passar de 30 FPS)\n", t, s.fast_n / 2);
          /* the game keeps trying to exceed 30 FPS: a 60 FPS patch is active. Notify once. */
          { static uint32_t base_fast; static int t_base = -1, told;
            if (t_base < 0 || t - t_base >= 60) { base_fast = last_fast; t_base = t; }
            if (!told && s.fast_n / 2 - base_fast / 2 >= 5000) { told = 1;
              fprintf(f, "  o jogo quer passar de 30 FPS (patch de 60 FPS ligado?)%s\n", vi_on("60 FPS") ? ": VI-Patch com 60 FPS ligado" : "");
              notify(vi_on("60 FPS") ? "LPZ: turn off VI-Patch's 60 FPS option - LPZ already makes it 60 FPS"
                                     : "LPZ: a 60 FPS game patch is on. Turn it off - LPZ already makes it 60 FPS"); } }
          last_fast = s.fast_n; } }
      { static int32_t last_fix; if (s.rate_fix != last_fix) { fprintf(f, "t=%d o jogo voltou para 30 Hz: 60 Hz de novo (%d vezes)\n", t, s.rate_fix); last_fix = s.rate_fix; } }
      if (t % 5 == 2) enforce_needs(pid, f, s.calls);   /* did another patch change resolution / motion blur? restore */
      if (g_rb_hold && t % 5 == 4 && s.stage == 5) {   /* rebuild failed or no valid textures: try again */
        if (g_native && (!g_ext_addr[0] || !g_ext_addr[1])) ext_scan(pid, f);
        int r = lsfg_rebuild(pid, f, &s); fprintf(f, "t=%d refazer de novo: ok=%d\n", t, r); }
      {   /* tearing: the game may ask for flips without vsync; the routine in the game flips on vsync (file /data/lpz/sem_vsync disables) */
        static uint32_t last_fm = 0xffffffffu, last_fv = 0xffffffffu;
        FILE *sv = dev_open("/data/lpz/sem_vsync"); uint32_t fv = sv ? 0u : 1u, fm = 0; if (sv) fclose(sv);
        if (fv != last_fv) { kernel_proc_copyin(pid, &fv, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, force_vsync), 4); last_fv = fv; }
        kernel_proc_copyout(pid, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, game_flip_mode), &fm, 4);
        if (fm != last_fm) { fprintf(f, "t=%d troca de tela: modo do jogo=%u (%s), forcar vsync=%u\n", t, fm, fm == 1 ? "vsync" : (fm == 2 || fm == 3 || fm == 6) ? "SEM vsync: rasga" : "outro", fv); last_fm = fm; }
      }
      g_rep_t = t; if (t == 20 || (t > 20 && t % 300 == 0)) { const char *rb; lpz_log_trim(); report_write(f, &s, &rb); }   /* (RC21d) */
      if (g_report_req) {   /* "Report a problem" from the menu */
        /* rate limit: 1 report every 15 min and at most 3 per day per console (kept in /data/lpz/report_envios) */
        time_t now = time(NULL); long last[3] = {0, 0, 0}; int nl = 0;
        FILE *rf = fopen("/data/lpz/report_envios", "r");
        if (rf) { while (nl < 3 && fscanf(rf, "%ld", &last[nl]) == 1) nl++; fclose(rf); }
        int recent = 0, today = 0;
        for (int i = 0; i < nl; i++) { if (now - last[i] < 15 * 60) recent = 1; if (now - last[i] < 24 * 3600) today++; }
        if (recent || today >= 3) {
          snprintf(g_msg, sizeof g_msg, recent ? "  Already sent. Try again in 15 min" : "  Limit reached: 3 reports a day");
          g_report_req = 0; ui_push(pid);
          goto report_done;
        }
        fflush(f); unsigned c = send_report(f, &s); char m[120];
        if (c) { rf = fopen("/data/lpz/report_envios", "w");
          if (rf) { fprintf(rf, "%ld\n", (long)now); for (int i = 0; i < nl && i < 2; i++) fprintf(rf, "%ld\n", last[i]); fclose(rf); } }
        if (c) { snprintf(g_msg, sizeof g_msg, "  Sent! Your ID: %s", g_player_id); snprintf(m, sizeof m, "LPZ: problem report sent (code %05X). Thanks!", c); }
        else if (!g_network) { snprintf(g_msg, sizeof g_msg, "  Network is off (network=0)"); snprintf(m, sizeof m, "LPZ: reports are off (network=0 in config.txt)"); }
        else { snprintf(g_msg, sizeof g_msg, "  Couldn't send. Check the internet"); snprintf(m, sizeof m, "LPZ: couldn't send the report. Check the PS5 internet connection"); }
        notify(m); g_report_req = 0; ui_push(pid);
      }
      report_done:;
      RD(); ov_update(pid, &s);
      if (s.req_stop && (g_rit_stg || s.al_us)) rit_off(pid);
      if (s.req_stop && g_sub_rc == 0) { fprintf(f, "a frame gen vai parar (tela do jogo mudou?): gancho da copia devolvido antes da desmontagem\n"); sub_uninstall(pid, f); g_sub_stg = 0; }   /* the teardown frees stg */
      if (s.stage == 5 && want_kind() != s.pipe_kind && !g_menu_open && !lp_out_ok(want_kind())) {   /* mode has no pipe at this output */
        static const int K2M0[] = {0, 1, 1, 1, 2, 4, 3, 5, 6, 7};
        fprintf(f, "modo %u sem pipe para a saida %ux%u: fica o modo %u\n", want_kind(), g_out_w, g_out_h, s.pipe_kind);
        g_set.modo = s.pipe_kind <= 9 ? K2M0[s.pipe_kind] : 7;
        snprintf(g_msg, sizeof g_msg, "  Not at %dp: %s", g_out_res, MODO_NAME[g_set.modo]); ui_push(pid);
        notify(g_set.modo == 6 ? "LPZ: Lossless at this resolution needs a new lossless.pack (LPZ Lossless Builder)" : "LPZ: this mode needs 4K output - set Output resolution to 4K (restart)");
      }
      if ((s.stage == 5 || (g_sw_dead && s.stage == 3)) && (want_kind() != s.pipe_kind || g_sw_retry) && !g_menu_open) {   /* only after the menu closes. (RC16) also after a failed switch */
        int drv = drv_lossless() || (s.pipe_kind == 8u && g_set.modo == 8 && g_drv_in);   /* (RC16) "motor 13" from Lossless + Guard was taken for the driving switch */
        g_sw_retry = 0;   /* (RC10) a driving switch (in or out), not a menu mode change */
        if (!drv) guard_set(want_kind());   /* mode switch from the menu: tear down and set up the other one. (RC10) not for the driving switch:
                                             * closing the game within 15 s of it must not turn the saved mode into MihawkGen */
        /* no system notification on a switch: the indicator shows "SWITCHING TO ..." */
        if (drv) fprintf(f, "t=%d motor: %s\n", t, drv_lossless() ? "dirigindo -> Lossless + Guard (o mesmo do menu)" : "a pe -> XRS");
        uint32_t old_kind = g_sw_dead ? 10u : s.pipe_kind; int r = pipe_switch(pid, f, &s, want_kind());
        if (r) g_drv_in = drv && drv_lossless() && want_kind() == 8;
        if (!r && want_kind() == 10 && g_combo_want && !g_combo_block) {   /* (RC16) the combo / sync pipe failed: plain XRS, which always works, before anything else */
          g_combo_block = 1; g_eng_mgs = g_eng_lss = 0;
          fprintf(f, "t=%d motor: a troca para %s falhou: volta para o XRS (Lossless/MihawkGen no XRS bloqueado ate um novo pedido)\n", t, cb_var_name(g_cb_var_want));
          r = pipe_switch(pid, f, &s, 10); if (r) { g_drv_in = 0; notify("LPZ: that engine did not start - back to XRS"); } }
        if (!r && drv) { g_drv_block = 1; fprintf(f, "t=%d motor: troca falhou, Lossless ao dirigir bloqueado nesta sessao\n", t); if (want_kind() != s.pipe_kind) r = pipe_switch(pid, f, &s, want_kind()); }
        if (!r && !drv) { char nm[96]; snprintf(nm, sizeof nm, "LPZ: %s didn't work - back to the previous mode", MODO_NAME[g_set.modo]); notify(nm); }
        snprintf(g_msg, sizeof g_msg, r ? "  Ready: %s" : "  Switch failed: reverting", MODO_NAME[g_set.modo]);
        if (!r && !drv) { static const int K2M[] = {0, 1, 1, 1, 2, 4, 3, 5, 6, 7}; g_set.modo = old_kind <= 9 ? K2M[old_kind] : old_kind == 10 ? 8 : old_kind == 11 ? 9 : old_kind == 12 ? 10 : old_kind == 13 ? 13 : old_kind == 14 ? 12 : 1; if (old_kind >= 1 && old_kind <= 3) g_set.fluxo = (int)old_kind - 1; pipe_switch(pid, f, &s, old_kind); }
        RD(); g_sw_dead = s.stage != 5;   /* (RC16) nothing runs: the next "motor N" / menu choice switches from here */
        if (g_sw_dead) fprintf(f, "t=%d motor: nenhum motor rodando (stage=%d): o proximo pedido troca daqui\n", t, s.stage);
        ui_push(pid);
        t_switch = t; gen_switch = s.gen_frames;
      }
      { /* (RC14) live engine switch from the PC: tune "motor N" (0 Off, 8 XRS, 6 Lossless + Guard, 7 MihawkGen + Guard, 12 MihawkGen in
         * XRS Sync timing, 13 Lossless in XRS Sync timing) = the same path as the big menu's engine confirmation (big_eng_apply); applied once per change */
        static float mt = -1.0f; float m = tune_num("motor", -1.0f);
        if (m != mt && !g_big && !g_menu_open) { mt = m; int e = (int)(m + 0.5f), ok = e == 0 || e == 6 || e == 7 || e == 8 || e == 12 || e == 13;
          if ((e == 6 || e == 13) && !lossless_ready()) ok = 0;
          if (ok && m >= 0) { if (e == 7 || e == 12) g_mgs_on = e == 12; if (e == 6 || e == 13) g_lss_on = e == 13;
            if (e == 12 || e == 13) g_combo_block = 0;   /* (RC16) a new explicit request tries the sync pipe again */
            g_sw_retry = g_sw_dead; big_eng_apply(e == 12 ? 7 : e == 13 ? 6 : e); g_eng_pend = -1; settings_save(); apply_live(pid); ui_push(pid);
            fprintf(f, "t=%d motor %d (tune): %s%s\n", t, e, big_eng_name(eng_cur()), g_eng_mgs ? " no tempo do XRS Sync (fluxo 12)" : g_eng_lss ? " no tempo do XRS Sync (fluxo 13)" : (e == 12 || e == 13) ? " (sync so na saida 4K: avulso)" : ""); }
          else if (m >= 0) fprintf(f, "t=%d motor %g (tune): recusado (0 Off, 8 XRS, 6 Lossless + Guard%s, 7 MihawkGen + Guard, 12 MihawkGen sync, 13 Lossless sync)\n", t, m, lossless_ready() ? "" : " - sem pacote"); } }
      { /* (RC10) lsg_hud: UI word 12 bit 4096 follows the pipe in use (driving switch) and the TEST row, live; one log line per change */
        g_cbg2_on = g_lp == &EXL && g_cb_var < 2 && g_cb_guard >= 2 ? g_cb_guard : 0;
        static uint32_t lsg_prev = 0xffffffffu; uint32_t lb = lsg_bit() | (g_lp == &EXL && g_cb_guard ? 0x10000000u | (uint32_t)g_cb_guard : 0u);   /* (RC13) + the Guard in the combo */
        if (s.stage == 5 && (s.pipe_kind == 8u || g_lp == &EXL) && lb != lsg_prev) { lsg_prev = lb; apply_live(pid); ui_push(pid);
          fprintf(f, "t=%d lsg_hud=%g: %s\n", t, tune_num("lsg_hud", 1.0f), lb ? "Guard fora do HUD; zonas fixas do HUD = quadro real N+1 onde a camada do HUD do jogo (ref -22 do Guard) tem conteudo, resto do HUD = Lossless"
                  : g_hdr_now ? "desligado (HDR): Guard como antes" : g_out_w != 3840u ? "desligado (saida abaixo do 4K): Guard como antes" : "Guard no HUD como antes"); }
        if (s.pipe_kind != 8u && g_lp != &EXL) lsg_prev = 0xffffffffu;
        { static int tc = -100, nc; if (s.stage == 5 && s.pipe_kind == 8u && g_ext_addr[2] && nc < 20 && t - tc >= 30) { tc = t; nc++;   /* (RC21e, read only) is it the HUD layer? mostly transparent = yes */
            fprintf(f, "t=%d camada do HUD (%s): %#lx formato %u %ux%u, alfa 0 em %d%% de 1024 pixels\n", t, g_hdr_now ? "HDR" : "SDR", g_ext_addr[2], g_ext_fmt[2], g_ext_w[2], g_ext_h[2], hud_alpha0_pct(pid, g_ext_addr[2], g_ext_w[2], g_ext_h[2])); } } }
      { /* (RC10) which engine renders, every 10 s (and at every change), so the log never has to be guessed */
        static int tm = -100; static uint32_t km = 0xffffffffu;
#ifdef LPZ_TEST_CODE
        if (s.stage == 5) st_tick(pid, f, t);
#endif   /* (RC12) read-only stencil / shadow-mask scan, tune stencil_cap 1 (off = nothing runs) */
        if (s.stage == 5 && (t - tm >= 10 || s.pipe_kind != km)) { tm = t; km = s.pipe_kind;
          const char *eng = s.pipe_kind == 10u ? (g_lp == &EXL ? (g_cb_var == 3 ? "Lossless sync" : g_cb_var == 2 ? "MihawkGen sync" : g_cb_var ? "XRS + MihawkGen (combo)" : "XRS + Lossless (combo)") : "XRS")
                          : s.pipe_kind == 8u ? (g_set.modo == 8 ? "Lossless + Guard (menu) - dirigindo" : "Lossless + Guard (menu)")
                          : s.pipe_kind == 9u ? "MihawkGen + Guard" : "outro";
          fprintf(f, "t=%d motor atual: %s (pipe %u, modo %d, Player state %s, fluxo %g, lsg_hud bit %s)\n", t, eng, s.pipe_kind, g_set.modo,
                  tune_num("combo_veic", 0.0f) >= 0.5f ? "veiculo" : "a pe", tune_num("fluxo", 0.0f), lsg_bit() ? "1" : "0"); } }
      if (s.stage == 5 && s.pipe_kind == 10 && !g_menu_open && t - t_switch >= 3 && (g_combo_want && !g_combo_block && g_combo_ok) != g_combo_act) {
        int on = !g_combo_act; fprintf(f, "t=%d combo: troca -> %s\n", t, on ? "XRS + Lossless" : "XRS");
        int r = pipe_switch(pid, f, &s, 10);
        if (!r || (on && !g_combo_act)) { if (on) g_combo_block = 1; fprintf(f, "t=%d combo: a troca falhou, fica o XRS (combo bloqueado ate reiniciar)\n", t);
          if (on) g_eng_mgs = g_eng_lss = 0;   /* (RC16) the menu shows the engine that runs */
          if (!r) pipe_switch(pid, f, &s, 10); notify("LPZ: Lossless optical flow didn't work - back to XRS"); remove(CB_GUARD); }
        cb_menu_sync(); ui_push(pid); RD(); g_sw_dead = s.stage != 5; t_switch = t; gen_switch = s.gen_frames;
      }
      if (s.stage == 5 && s.pipe_kind == 8u && g_lp == &LG50 && !g_menu_open && !g_big && t - t_switch >= 5 && lsv_want(8u) != g_lsv_area) {   /* (RC21e) ls_hdr_vet changed */
        static int nfail; if (nfail < 2) { fprintf(f, "t=%d ls_hdr_vet=%d: motor Lossless remontado (%s)\n", t, !g_lsv_area, g_lsv_area ? "memoria de antes, sem copia" : "94 MiB, com a area da copia");
          int r = pipe_switch(pid, f, &s, 8); if (!r) { nfail++; fprintf(f, "t=%d ls_hdr_vet: a remontagem falhou\n", t); }
          ui_push(pid); RD(); g_sw_dead = s.stage != 5; t_switch = t; gen_switch = s.gen_frames; } }
      if (g_combo_act && s.stage == 5) { if (g_combo_t0 < 0) g_combo_t0 = t; else if (g_combo_t0 < (1 << 29) && t - g_combo_t0 >= 15) { remove(CB_GUARD); g_combo_t0 = 1 << 30; fprintf(f, "t=%d combo: 15 s rodando ok\n", t); } }
      if ((g_modo_saved != g_set.modo || g_fluxo_saved != g_set.fluxo) && want_kind() == s.pipe_kind && t - t_switch >= 10 && s.gen_frames > gen_switch + 200) {
        g_modo_saved = g_set.modo; g_fluxo_saved = g_set.fluxo; settings_save(); fprintf(f, "modo %d confirmado e gravado\n", g_set.modo);
      }
      if (g_guard_on && t - g_guard_t >= 15 && s.stage == 5 && s.gen_frames + s.solo_frames > g_guard_frames + 300) { remove(MODE_GUARD); g_guard_on = 0; fprintf(f, "protecao: modo %u ok\n", s.pipe_kind); }
      if (!g_guard_on && g_guard_t < 0) { g_guard_t = t; g_guard_frames = s.gen_frames + s.solo_frames; g_guard_on = 1; }
      if (t == 30 && g_ib && s.gen_frames + s.solo_frames > 300) { remove("/data/lpz/ib_em_teste"); fprintf(f, "lista por ponteiro: ok\n"); }
      if (g_hdr) { FILE *hv = dev_open("/data/lpz/hdr_com_vetores"); int arq = hv != NULL; if (hv) fclose(hv);
        /* In HDR the game's vector texture is unreliable for the Guard modes, so vectors stay off there unless
         * the file hdr_sem_vetores says otherwise. */
        int prov = g_ext_w[0] && abs((int)g_ext_h[0] * 16 - (int)g_ext_w[0] * 9) > 16;
        int lsv = g_lp == &LG50 && g_set.modo == 6 && g_lsv_area && lsv_want(8u);   /* (RC21e) ls_hdr_vet: vectors only while the copy is in use */
        int nv = g_set.modo == 8 ? (prov || (sy_nomet() && (g_vc_fase != 2 || g_lsv_hold))) : lsv ? (prov || g_vc_fase != 2 || g_lsv_hold) : (!arq || prov);   /* XRS keeps vectors on in HDR (copy); only the provisional loading texture is excluded */
        if (nv != g_hdr_novec) { g_hdr_novec = nv; apply_live(pid); ui_push(pid); g_ov_dirty = 1;
          fprintf(f, "t=%d HDR: vetores do jogo %s (%s, %ux%u)\n", t, nv ? "DESLIGADOS" : "ligados",
                  prov ? "textura provisoria do carregamento" : sy_nomet() && g_set.modo == 8 ? (nv ? "Guard esperando a copia" : "Guard na copia dos vetores") : arq ? "arquivo hdr_com_vetores" : lsv ? (nv ? "ls_hdr_vet 1: esperando a copia" : "ls_hdr_vet 1: copia dos vetores, Guard igual ao SDR") : "padrao em HDR", g_ext_w[0], g_ext_h[0]); } }
      if (g_hdr) { FILE *hg = dev_open("/data/lpz/hdr_sem_guard"); int on = hg == NULL; if (hg) fclose(hg);   /* file present: plain generator in HDR */
        if (on != g_hdr_guard) { g_hdr_guard = on; apply_live(pid); ui_push(pid); fprintf(f, "t=%d HDR: Guard %s (arquivo hdr_sem_guard)\n", t, on ? "ligado" : "parado"); } }
      if (dev_on("/data/lpz/capturar")) { remove("/data/lpz/capturar"); capture(pid, f, &s); RD(); }
      if (dev_on("/data/lpz/capturar_bancada")) { int K = 3; FILE *kf = fopen("/data/lpz/capturar_bancada", "r"); if (kf) { if (fscanf(kf, "%d", &K) != 1) K = 3; fclose(kf); }
        remove("/data/lpz/capturar_bancada"); bench_capture(pid, f, &s, K); RD(); }   /* (TEST81) */
      if (dev_on("/data/lpz/capturar_taa")) { int K = TAA_NCAP; FILE *kf = fopen("/data/lpz/capturar_taa", "r"); if (kf) { if (fscanf(kf, "%d", &K) != 1) K = TAA_NCAP; fclose(kf); }
        remove("/data/lpz/capturar_taa"); RD(); taa_capture(pid, f, &s, K); fflush(f); RD(); }   /* (TEST93-TAA) */
      if (dev_on("/data/lpz/gravar")) { remove("/data/lpz/gravar"); record(pid, f, &s); RD(); }
#if defined(LPZ_CAPFULL) || defined(LPZ_TEST_CODE)   /* dcbdump in test builds (read-only) */
      if (dev_on("/data/lpz/dcbdump")) { RD(); dcb_dump(pid, f, &s); fflush(f); }
#endif
      if (t == 20 || (t > 0 && t % 120 == 0)) space_report(f, &s);
      rapido_tick(f, t);
      veil_tick(pid, f, t, s.pipe_kind, s.stage);
      if (g_vg_hold && s.stage == 5 && (g_vg_early || (g_rapido ? t % 2 == 0 : t % 5 == 0)) && s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES && LP_PIPES[s.pipe_kind - 1]->need_ext) {
        uint64_t a0 = g_ext_addr[0], a1 = g_ext_addr[1], a2 = g_ext_addr[2];
        int r = 0;
        if (g_vg_early) {   /* intro skipped: the textures are already final; wait for the 3D scene to show up in depth */
          static int live, full, logt = -100, last_ok = -1;
          uint32_t nz, chg, nz2 = 0, chg2 = 0;
          int ok = dp_probe(pid, 0, g_ext_addr[1], g_ext_w[1], g_ext_h[1], &nz, &chg), tot = ok * 64;
          int ok2 = g_ext_addr[6] ? dp_probe(pid, 1, g_ext_addr[6], g_ext_w[6], g_ext_h[6], &nz2, &chg2) : 0;   /* the other candidate */
          (void)ok2;
          if (nz2 > nz) { nz = nz2; chg = chg2; }
          int has = ok && nz * 5 >= (uint32_t)tot;              /* >= 20% of the samples with content (same threshold as the GPU counter) */
          full = has ? full + 1 : 0;
          live = has && chg * 50 >= (uint32_t)tot ? live + 1 : 0; /* and >= 2% changing from one second to the next */
          if (t - logt >= 5 || ok != last_ok) { logt = t; last_ok = ok; fprintf(f, "t=%d jogo comecou? profundidade %u de %d com conteudo, %u mudaram (leitura %d de 16)\n", t, nz, tot, chg, ok); }
          r = live >= 2 || full >= 10 || (!ok && t >= 10);       /* live scene for 2 s; or full and static for 10 s (pause); or no reading: 10 s */
          if (r) fprintf(f, "t=%d jogo comecou (%s)\n", t, live >= 2 ? "cena 3D na profundidade" : full >= 10 ? "profundidade cheia" : "sem leitura da profundidade: por tempo");
        } else if ((g_rapido ? (ext_scan_quick(pid, f, 1) == 1 || (t % 10 == 0 && ext_scan(pid, f))) : ext_scan(pid, f)) && ext_ready() && ext_fits()) {
          /* (79) loading screen: the short search every 2 s (accepted only with the known good textures), the full one every 10 s
           * (before: the full 1.7 GB one every 5 s, ~7 s each, competing with the game's own loading) */
          int ch = g_ext_addr[0] != a0 || g_ext_addr[1] != a1 || g_ext_addr[2] != a2;
          r = ch ? lsfg_rebuild(pid, f, &s) : 1;
        }
        {
          if (r) { g_vg_hold = 0; g_vg_early = 0; g_vg_started = 1; apply_live(pid); t_vg_on = t; fprintf(f, "t=%d vetores do jogo prontos: frame gen ligada\n", t);
                   { char hm[160], ip[32]; g_web_pid = pid; web_open();
      (void)ip; (void)hm; } }
        }
        RD();
      }
      if (!g_vg_hold && t_vg_on >= 0 && (t == t_vg_on + 30 || t == t_vg_on + 120) && s.stage == 5 && s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES && LP_PIPES[s.pipe_kind - 1]->need_ext) {
        uint64_t a0 = g_ext_addr[0], a1 = g_ext_addr[1], a2 = g_ext_addr[2];
        fprintf(f, "t=%d nova busca das texturas do jogo\n", t);
        int sc = ext_scan(pid, f);
        if ((sc && (g_ext_addr[0] != a0 || g_ext_addr[1] != a1 || g_ext_addr[2] != a2) && ext_fits()) ||
            (g_native && (!g_ext_addr[0] || !g_ext_addr[1]))) {   /* dropped (outside the map): lsfg_rebuild pauses frame generation */
          int r = lsfg_rebuild(pid, f, &s); fprintf(f, "  texturas mudaram: tabelas e listas refeitas ok=%d\n", r);
        }
        RD();
      }
      /* Depth: every frame the GPU counts how many samples of each candidate have content (e[4] the chosen one,
       * e[5] the other). In game the real one is full and the menu's is empty; swap if the chosen one stays empty. */
      if (!g_vg_hold && s.stage == 5 && s.pipe_kind >= 1 && s.pipe_kind <= LP_NPIPES && LP_PIPES[s.pipe_kind - 1]->need_ext) {
        static int empty, logt = -100; int ei = -1;
        for (uint32_t i = 0; i < g_lp->nimages; i++) if (g_lp->images[i].w == 64 && g_lp->images[i].h == 1 && g_lp->images[i].fmt == 22) ei = (int)i; if (g_lp == &EXL && g_cb_var >= 2) ei = hud_ext_img();   /* (RC14) sync: EX's EXT (6), never the Guard's own (31) */
        uint32_t mx[7] = {0, 0, 0, 0, 0, 0, 0}, e[16], lm[16] = {0};   /* e[8..15]: garbage measurement */
        if (ei >= 0) for (int q = 0; q < 12; q++) { if (!kernel_proc_copyout(pid, lp_img_addr(ei), e, 64)) { for (int z = 0; z < 7; z++) if (e[z] > mx[z]) mx[z] = e[z]; if (e[6] >= lm[6]) memcpy(lm, e, 64); } usleep(3000); }
        if (sy_nomet()) { memset(mx, 0, sizeof mx); memset(lm, 0, sizeof lm); }   /* (RC25c) not written on this engine: old memory */
        uint32_t smp = (mx[0] / 4u) * (mx[1] / 4u);
        if (smp && mx[4] > smp / 5u && !g_dp_good) { g_dp_good = g_ext_addr[1]; fprintf(f, "t=%d profundidade %#lx com conteudo: travada\n", t, g_dp_good); }
        /* fallback (only if the known one does not exist this session): switch once to the one with content; never after locking */
        empty = (!g_dp_good && smp && g_ext_addr[6] && mx[4] < smp / 100u && mx[5] > smp / 20u) ? empty + 1 : 0;
        uint32_t lxn = tune_num("lixo_marca", 1.0f) >= 0.5f ? mx[6] - (lm[8] < mx[6] ? lm[8] : mx[6]) : mx[6];   /* (RC18) without the -10000 markers (no vector only in their pixels) */
        { static int lixo_prev = -1; int lixo = smp && lxn * 200u > smp;   /* garbage in the vectors (vg_ext counts it in e[6]): the mid frame becomes a copy of N+1 */
          if (lixo != lixo_prev || (lixo && t - logt >= 10)) fprintf(f, "t=%d vetores do jogo: %s (%u de %u amostras com lixo, %ux%u)\n", t, lixo ? "COM LIXO - meio sem vetor (copia)" : "ok", lxn, smp, g_ext_w[0], g_ext_h[0]);
          if (lixo && t - logt >= 10) { float vx, vy; memcpy(&vx, &lm[14], 4); memcpy(&vy, &lm[15], 4);   /* where the garbage comes from */
            fprintf(f, "t=%d lixo medido: %u de %u com -10000 exato, area x %d..%u y %d..%u (de %ux%u), exemplo (%g, %g)\n", t, lm[8], lm[6], lm[10] ? (int)g_ext_w[0] - (int)lm[10] : -1, lm[9], lm[13] ? (int)g_ext_h[0] - (int)lm[13] : -1, lm[11], g_ext_w[0], g_ext_h[0], vx, vy); } lixo_prev = lixo; }
        sub_install(pid, f, s.stg, s.fn_submit); gancho_tick(pid, f, &s, t); pausa_tick(f, t, mx[2], smp); vcopy_tick(pid, f, &s, t, lxn, smp);
        if (g_native && (lp_out_1080() || lp_out_1440())) ui_roots_tick(pid, f, t);   /* (RC4) */
        if (g_set.modo == 8) { prota_log(pid, f, t); combo_ramp_tick(pid, f, t); veh_probe(pid, f, t); }   /* (RC9) XRS (4K): every 30 s the protected % with blur_prota */
        if (g_native && (lp_out_1080() || lp_out_1440()) && hud_live_tick(pid, f, t) && ext_fits()) {   /* (RC6) */
          int r = lsfg_rebuild(pid, f, &s); fprintf(f, "  camada do HUD nova: tabelas e listas refeitas ok=%d\n", r); }
        if (t - logt >= 10) sub_report(pid, f);
        if (t - logt >= 10) { logt = t; fprintf(f, "t=%d profundidade: escolhida %#lx com conteudo %u, outra %#lx com %u (de %u amostras), mudou %u\n", t, g_ext_addr[1], mx[4], g_ext_addr[6], mx[5], smp, mx[2]); }
        /* Frozen texture: the GPU count (e[4]) identical for 6 s in a row and e[2] (changed) under 1% = the game stopped writing to it.
         * Scan again (at most every 30 s); if the textures changed, rebuild. */
        { static uint32_t last4 = 0xffffffffu; static int same = 0, t_fz = -100;
          same = (smp && mx[4] == last4 && mx[2] < smp / 100u) ? same + 1 : 0;   /* (RC21b) and almost nothing changed (e[2] < 1% of the samples): a saturated e[4] with live content is not frozen */ last4 = mx[4];
          if (same >= 6 && t - t_fz >= 30) { t_fz = t; same = 0;
            uint64_t a0 = g_ext_addr[0], a1 = g_ext_addr[1], a2 = g_ext_addr[2];
            fprintf(f, "t=%d textura congelada? profundidade %#lx com %u igual ha 6 s (vetores %#lx %ux%u): nova busca\n", t, a1, mx[4], a0, g_ext_w[0], g_ext_h[0]);
            int sc = ext_scan(pid, f);
            if (sc && (g_ext_addr[0] != a0 || g_ext_addr[1] != a1 || g_ext_addr[2] != a2) && ext_fits()) {
              int r = lsfg_rebuild(pid, f, &s); fprintf(f, "t=%d  congelada: texturas novas (vetores %#lx %ux%u, profundidade %#lx) refeito ok=%d\n", t, g_ext_addr[0], g_ext_w[0], g_ext_h[0], g_ext_addr[1], r);
            } else fprintf(f, "t=%d  congelada: busca achou as mesmas (sc=%d %ux%u)\n", t, sc, g_ext_w[0], g_ext_h[0]);
          } }
        if (empty >= 2) {
          empty = 0;
          uint64_t ta = g_ext_addr[1]; uint32_t tw = g_ext_w[1], th = g_ext_h[1], tsw = g_ext_sw[1], td[8];
          memcpy(td, g_ext_desc[1], sizeof td);
          g_ext_addr[1] = g_ext_addr[6]; g_ext_w[1] = g_ext_w[6]; g_ext_h[1] = g_ext_h[6]; g_ext_sw[1] = g_ext_sw[6]; memcpy(g_ext_desc[1], g_ext_desc[6], sizeof td);
          g_ext_addr[6] = ta; g_ext_w[6] = tw; g_ext_h[6] = th; g_ext_sw[6] = tsw; memcpy(g_ext_desc[6], td, sizeof td);
          int r = lsfg_rebuild(pid, f, &s);
          fprintf(f, "t=%d profundidade vazia (%u de %u): trocada para %#lx, refeito ok=%d\n", t, mx[4], smp, g_ext_addr[1], r);
        }
      }
      if (find_game() != pid) { fprintf(f, "jogo fechou apos %d s, gerados=%lu\n", t, s.gen_frames);
#ifdef G6_EMBEDDED
        g6_shutdown();
#endif
        fclose(f); return 0; }
      RD();
#ifdef LPZ_LATENCY_TEST
      ls_pace_tick(pid, f, &s, t);   /* (RC21e) before sync_tick: an engine change resets the rule first */
      sync_tick(pid, f, &s, t);   /* XRS Sync */
      if (g_lp == &LG50 && g_set.modo == 6 && s.stage == 5) { static int rt = -1; if (t != rt) { rt = t; res_auto_tick(pid, f, t, 0, 99.0); } }   /* (RC13) dynamic resolution in the Lossless + Guard engine: game busy time + our list's GPU time */
      diag_pausa(pid, f, t);      /* pause-menu diagnostic, read-only, only with /data/lpz/diag_pausa_on */
      passo_tick(pid, f, t, &s);   /* (RC25d) */
      tune_tick(pid, f, &s, t);   /* live parameters (tune.txt) and scripted stick (auto_analogico) */
#endif
      if (t % 5 == 2) {   /* test: /data/lpz/warp_pct = stick turn strength (0..150 %, no file = 0: RC18, approved with 0) */
        static uint32_t wp_prev = 0xffffffffu; uint32_t wp = 0; FILE *wf = dev_open("/data/lpz/warp_pct");
        if (wf) { if (fscanf(wf, "%u", &wp) != 1) wp = 0; fclose(wf); }
        if (wp > 150) wp = 150;
        if (wp != wp_prev) { kernel_proc_copyin(pid, &wp, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, warp_pct), 4); fprintf(f, "t=%d warp: forca %u%%\n", t, wp); wp_prev = wp; }
      }
#ifdef LPZ_RES_TEST
      if (t % 5 == 3) {   /* test: /data/lpz/res_live = % (40..start-up value); boot3 makes the game read the scale from BASE+0xE7C6FC0. Only lowers, down from the start-up resolution */
        static int boot_pct = -1, prev = -1;
        const uint64_t RL = BASE + 0xE7C6FC0ULL;
        if (boot_pct < 0) { float f0 = 0; kernel_proc_copyout(pid, RL, &f0, 4);
          boot_pct = (f0 > 0.3f && f0 < 0.7f) ? (int)(f0 * 100.0f + 0.5f) : 0;
          fprintf(f, "t=%d resolucao viva: %s (abertura %d%%)\n", t, boot_pct ? "ligada" : "desligada", boot_pct); }
        if (boot_pct) { int p = boot_pct; FILE *rf = fopen("/data/lpz/res_live", "r");
          if (rf) { if (fscanf(rf, "%d", &p) != 1) p = boot_pct; fclose(rf); }
          if (p < 40) p = 40; if (p > boot_pct) p = boot_pct;
          if (p != prev) { float fs = p / 100.0f; kernel_proc_copyin(pid, &fs, RL, 4);
            fprintf(f, "t=%d resolucao viva: %d%% (%dx%d)\n", t, p, 3840 * p / 100, 2160 * p / 100); prev = p; } }
      }
#endif
      if (t == 10 || t == 30 || t == 60 || t == 90 || (t > 90 && t % 60 == 0)) pace_report(f, &s);
      rit_tick(pid, f, &s, t);
      if (s.stage == 5) trip_sample(&s);
      if (t % 30 == 0) { resumo30(pid, f, t, &s); trip_report(f, t, &s); }
      { /* real display refresh rate: frame generation is built for 60 Hz; at 120 Hz the pacing breaks */
        /* Measured against the wall clock: the loop's "t" is not a real second. */
        static uint64_t vb0, vms0; static int vt0 = -1, hz_logged, hz120_warned, hz_hi;
        struct timespec vts; clock_gettime(CLOCK_MONOTONIC, &vts); uint64_t vms = (uint64_t)vts.tv_sec * 1000 + vts.tv_nsec / 1000000;
        if (s.vbl_count && (vt0 < 0 || vms - vms0 >= 5000)) {
          if (vt0 >= 0 && s.vbl_count > vb0) {
            double hz = (double)(s.vbl_count - vb0) * 1000.0 / (double)(vms - vms0); g_diag.hz = (int)(hz + 0.5);
            int hi = hz > 100 && hz < 140; hz_hi = hi ? hz_hi + 1 : 0;
            if (!hz_logged || (hz > 100) != (hz_logged > 100)) { fprintf(f, "t=%d tela: %.0f Hz\n", t, hz); hz_logged = (int)hz; }
            if (hz_hi >= 2 && !hz120_warned) { hz120_warned = 1;
              /* VI-Patch may force the display to 120 Hz: the notice says what to change. */
              if (vi_on("120 Hz")) { fprintf(f, "  (VI-Patch com 120 Hz ligado)\n"); notify("LPZ: VI-Patch's 120 Hz option is on. Turn it off in VI-Patch for smooth 60 FPS"); }
              else notify("LPZ: your PS5 outputs 120 Hz. Set video output to 60 Hz for smooth 60 FPS"); }
          }
          vb0 = s.vbl_count; vt0 = t; vms0 = vms;
        } }
      if (t % 30 == 5 && s.pipe_kind >= 1 && g_lp->scr_wave) {    /* the game's scratch register (saved by the list) */
        uint32_t tr = 0xdeadbeef; kernel_proc_copyout(pid, s.va + g_lp->off_mark + 0x100, &tr, 4);
        fprintf(f, "t=%d TMPRING do jogo=%#x (o nosso=%#x)\n", t, tr, g_lp->scr_waves | ((g_lp->scr_wave >> 10) << 12));
      }
      if (t % 60) { if (s.stage < 0) break; lc = s.calls; lg = s.gen_frames; continue; }
#else
    for (int t = 0; t < DUR; t++) {
      sleep(1); RD(); ov_update(pid, &s);
      if (t == 10 || t == 25) pace_report(f, &s);
#endif
      fprintf(f, "t=%2d stage=%d chamadas/s=%lu gerados/s=%lu palavras=%u skip(esp=%lu ruim=%lu idx=%lu espera=%lu rc=%#x)\n", t + 1, s.stage,
              s.calls - lc, s.gen_frames - lg, s.last_words, s.skip_space, s.skip_bad, s.skip_idx, s.skip_wait, s.wait_rc);
      lc = s.calls; lg = s.gen_frames;
      if (s.stage < 0) break;
    }
  }
  taa_uninstall(pid, f);   /* (TEST93-TAA) no-op unless a capture was cut short */
  passo_set(pid, f, 0, 0, "frame gen desligando");   /* (RC25d) */
  rit_off(pid); sub_uninstall(pid, f);   /* before the staging area goes away */
  if (pad_rc == 0) { int r2 = write_code(pid, MH_PAD_GOT, &pad_orig, 8); fprintf(f, "controle devolvido rc=%d\n", r2); }
  if (rate_rc == 0) { uint32_t z0 = 0; kernel_proc_copyin(pid, &z0, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, rate_hooked), 4);
    int r3 = write_code(pid, MH_RATE_GOT, &rate_orig, 8); fprintf(f, "taxa do jogo devolvida rc=%d\n", r3); }
  SETI(req_stop, 1);
  /* Rest mode: the notice arrives ~130 ms before the console freezes the game. The stop request above takes
   * effect on the next frame; wait briefly for the game to release the memory. */
  for (i = 0; i < 50; i++) { usleep(100000); RD(); if (s.stage == 9 || s.stage == -1 || s.stage == -2 || s.stage == -4) break;
    if (g_rest_stop) { int gs = game_state(pid); if (gs == 2) break; if (gs == 1) { i--; continue; } } }
  fprintf(f, "taxa de troca: 60Hz rc=%#x  volta 30Hz rc=%#x\n", s.rc_rate, s.rc_rate_back);
  fprintf(f, "parada: stage=%d munmap=%#x release=%#x gerados=%lu\n", s.stage, s.rc_munmap, s.rc_release, s.gen_frames);
  int urc = write_code(pid, HOOK, ORIG, 5);
  kernel_proc_copyout(pid, HOOK, cur, 5);
  fprintf(f, "desinstalado rc=%d original=%d\n", urc, !memcmp(cur, ORIG, 5));
  fclose(f);
#ifdef G6_EMBEDDED
  g6_shutdown();
#endif
#ifdef AUTO
  if (g_rest_stop) { FILE *rp = fopen("/data/lpz/repouso_parou", "w"); if (rp) fclose(rp); return 0; }   /* the launcher is told on wake */
  usleep(1500000);
  if (!game_gone(pid) && find_game() == pid) { char m[200]; snprintf(m, sizeof m, "LPZ: 60 FPS stopped%s. The game keeps running at 30 FPS", g_why); notify(m); }
#else
  notify(MODE == 1 ? "LPZ: MihawkGen snapshot ready" : "LPZ: MihawkGen OFF");
#endif
  return 0;
}
