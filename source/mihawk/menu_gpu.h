/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU-drawn menu: the injector builds a small draw list (shapes + glyphs, a few KB) and the ovmenu2
 * compute pass draws it every frame. The glyph atlas (Inter + Noto Sans CJK SC, menu_atlas_sc.h) is uploaded once.
 * Coordinates are 4K output pixels. The list carries a tile grid (MG_TILE px) so each pixel only
 * looks at the commands of its tile.
 * Buffer layout (u32 words):
 *   [0] 'MGL1' [1] ncmd [2] tiles x [3] tiles y [4] MG_TILE [5] table start [6] index start
 *   [7] command start [8] background on [9] background rgb [10] alpha0 (f) [11] alpha1 (f) [12] xa (f) [13] xb (f)
 *   table: per tile (start | count << 20) into the indices; indices: u16, two per word; commands: 8 words each. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "menu_atlas_sc.h"
#include "menu_zh.h"
// EX, EX1080 and EX1440: 468480 readable words, then three 64 KiB
// list slots and two blur images inside the 0x6d0000 panel allocation.
_Static_assert(MG_AW == 2048 && sizeof MG_ATLAS <= 468480u * 4, "menu atlas descriptor");
_Static_assert(sizeof MG_ATLAS <= 0x1d0000 && 0x1d0000 + 0x30000 + 2 * 0x90000 <= 0x6d0000,
               "menu image bounds");

// Even counting both languages, glyph metrics and the two 128-byte
// formatting buffers, the menu data fits in the previous R8 atlas alone.
_Static_assert(sizeof menu_strings / sizeof *menu_strings == MG_STRINGS, "rerun mkmenu.py");
_Static_assert(sizeof MG_ATLAS + MG_TABLE_BYTES + sizeof menu_strings + MG_TEXT_BYTES +
               sizeof menu_en + 2 * 128 <= 1873920u, "menu data budget");

#define MG_W 3840
#define MG_H 2160
#define MG_TILE 64
#define MG_TX (MG_W / MG_TILE)
#define MG_TY ((MG_H + MG_TILE - 1) / MG_TILE)
#define MG_MAXCMD 4096
#define MG_MAXIDX 16384
enum { MGK_RECT = 1, MGK_LINE, MGK_TRI, MGK_RING, MGK_GLYPH };
struct mg_cmd { uint32_t k; float a, b, c, d; uint32_t p, col, q; };
static struct mg_cmd g_mg[MG_MAXCMD]; static int g_mgn;
static float g_mg_bg[6]; static int g_mg_bgon;   /* rgb (0..1 unused), alpha0, alpha1, xa, xb */
static uint32_t g_mg_bgrgb;
static uint32_t mg_rgba(int r, int g, int b, int a) { return (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (uint32_t)a << 24; }
static uint32_t mg_fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mg_begin(void) { g_mgn = 0; g_mg_bgon = 0; }
static void mg_push(uint32_t k, float a, float b, float c, float d, uint32_t p, uint32_t col, uint32_t q) {
  if (g_mgn < MG_MAXCMD) g_mg[g_mgn++] = (struct mg_cmd){k, a, b, c, d, p, col, q};
}
/* background: blurred + darkened game frame; alpha goes linearly from a0 (x <= xa) to a1 (x = xb), 0..255 */
static void mg_background(int r, int g, int b, float a0, float a1, float xa, float xb) {
  g_mg_bgon = 1; g_mg_bgrgb = mg_rgba(r, g, b, 0); g_mg_bg[0] = a0; g_mg_bg[1] = a1; g_mg_bg[2] = xa; g_mg_bg[3] = xb;
}
static void mg_rect(float x0, float y0, float x1, float y1, uint32_t col) { mg_push(MGK_RECT, x0, y0, x1, y1, 0, col, 0); }
static void mg_line(float x0, float y0, float x1, float y1, float w, uint32_t col) { mg_push(MGK_LINE, x0, y0, x1, y1, mg_fbits(w), col, 0); }
static void mg_tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) { mg_push(MGK_TRI, x0, y0, x1, y1, mg_fbits(x2), col, mg_fbits(y2)); }
static void mg_ring(float cx, float cy, float r, float w, uint32_t col) { mg_push(MGK_RING, cx, cy, r, w, 0, col, 0); }
/* text */
static uint32_t mg_utf8(const char **s) {
  const unsigned char *p = (const unsigned char *)*s; uint32_t c = *p++;
  if (c >= 0xF0) { c = (c & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63); p += 3; }
  else if (c >= 0xE0) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
  else if (c >= 0xC0) { c = (c & 31) << 6 | (p[0] & 63); p += 1; }
  *s = (const char *)p; return c;
}
static const struct mg_glyph *mg_lookup(int f, uint32_t cp) {
  const struct mg_font *F = &MG_FONTS[f];
  int lo = 0, hi = F->ncp;
  while (lo < hi) {
    int i = (lo + hi) / 2;
    if (F->cp[i] == cp) return &F->g[i];
    if (F->cp[i] < cp) lo = i + 1; else hi = i;
  }
  return 0;
}
static const struct mg_glyph *mg_find(int f, uint32_t cp) {
  if (cp < 0x2000 || f == MGF_SYM || cp == 0x203a || cp == 0x2192)
    return mg_lookup(f, cp);
  const struct mg_glyph *g = 0;
  if (f == MGF_S16 || f == MGF_S17 || f == MGF_R17) g = mg_lookup(MGF_ZH30, cp);
  if (f == MGF_S24 || f == MGF_S26 || f == MGF_S28 || f == MGF_R28 || f == MGF_B32)
    g = mg_lookup(MGF_ZH46, cp);
  return g ? g : mg_lookup(MGF_ZH36, cp);
}
static float mg_text_w(int f, const char *s) { float w = 0; while (*s) { const struct mg_glyph *g = mg_find(f, mg_utf8(&s)); if (g) w += g->adv; } return w; }
/* anchors as in PIL: 'l'/'m'/'r' horizontal; 's' baseline, 'a' ascender top, 'm' middle */
static float mg_text(int f, float x, float y, const char *s, const char *anchor, uint32_t col) {
  const struct mg_font *F = &MG_FONTS[f]; float w = mg_text_w(f, s);
  if (anchor[0] == 'm') x -= w / 2; else if (anchor[0] == 'r') x -= w;
  float base = anchor[1] == 's' ? y : anchor[1] == 'a' ? y + F->asc : y + (F->asc - F->desc) / 2;
  for (float xx = x; *s;) {
    const struct mg_glyph *g = mg_find(f, mg_utf8(&s)); if (!g) continue;
    if (g->w) { float gx = floorf(xx + g->bx + .5f), gy = floorf(base + g->by + .5f);
      mg_push(MGK_GLYPH, gx, gy, g->w, g->h, (uint32_t)g->ax | (uint32_t)g->ay << 16, col, 0); }
    xx += g->adv;
  }
  return w;
}
static void mg_mask(uint32_t cp, float x, float y, uint32_t col) {   /* brand symbol (SYM font), top-left corner */
  const struct mg_glyph *g = mg_find(MGF_SYM, cp); if (!g) return;
  mg_push(MGK_GLYPH, floorf(x + .5f), floorf(y + .5f), g->w, g->h, (uint32_t)g->ax | (uint32_t)g->ay << 16, col, 0);
}
/* Close the list: bounding box of each command -> tiles. Returns the words written to out (0 = did not fit). */
static void mg_bbox(const struct mg_cmd *c, float *x0, float *y0, float *x1, float *y1) {
  switch (c->k) {
    case MGK_RECT: *x0 = c->a; *y0 = c->b; *x1 = c->c; *y1 = c->d; break;
    case MGK_GLYPH: *x0 = c->a; *y0 = c->b; *x1 = c->a + c->c; *y1 = c->b + c->d; break;
    case MGK_RING: *x0 = c->a - c->c - c->d; *y0 = c->b - c->c - c->d; *x1 = c->a + c->c + c->d; *y1 = c->b + c->c + c->d; break;
    case MGK_LINE: { float w; memcpy(&w, &c->p, 4); *x0 = fminf(c->a, c->c) - w; *x1 = fmaxf(c->a, c->c) + w; *y0 = fminf(c->b, c->d) - w; *y1 = fmaxf(c->b, c->d) + w; break; }
    default: { float x2, y2; memcpy(&x2, &c->p, 4); memcpy(&y2, &c->q, 4);
      *x0 = fminf(fminf(c->a, c->c), x2) - 1; *x1 = fmaxf(fmaxf(c->a, c->c), x2) + 1; *y0 = fminf(fminf(c->b, c->d), y2) - 1; *y1 = fmaxf(fmaxf(c->b, c->d), y2) + 1; }
  }
}
static int mg_finish(uint32_t *out, int cap_words) {
  static uint16_t cnt[MG_TX * MG_TY], fillp[MG_TX * MG_TY]; static uint32_t start[MG_TX * MG_TY]; static uint16_t idx[MG_MAXIDX];
  int t0[MG_MAXCMD], t1[MG_MAXCMD], u0[MG_MAXCMD], u1[MG_MAXCMD];
  memset(cnt, 0, sizeof cnt);
  for (int i = 0; i < g_mgn; i++) {
    float x0, y0, x1, y1; mg_bbox(&g_mg[i], &x0, &y0, &x1, &y1);
    t0[i] = (int)fmaxf(0, floorf(x0 / MG_TILE)); t1[i] = (int)fminf(MG_TX - 1, floorf((x1 - .001f) / MG_TILE));
    u0[i] = (int)fmaxf(0, floorf(y0 / MG_TILE)); u1[i] = (int)fminf(MG_TY - 1, floorf((y1 - .001f) / MG_TILE));
    for (int ty = u0[i]; ty <= u1[i]; ty++) for (int tx = t0[i]; tx <= t1[i]; tx++) cnt[ty * MG_TX + tx]++;
  }
  uint32_t tot = 0; for (int t = 0; t < MG_TX * MG_TY; t++) { start[t] = tot; tot += cnt[t]; fillp[t] = 0; if (cnt[t] > 4095) return 0; }
  if (tot > MG_MAXIDX) return 0;
  for (int i = 0; i < g_mgn; i++)   /* in order: pixels draw commands in the order they were issued */
    for (int ty = u0[i]; ty <= u1[i]; ty++) for (int tx = t0[i]; tx <= t1[i]; tx++) { int t = ty * MG_TX + tx; idx[start[t] + fillp[t]++] = (uint16_t)i; }
  int oT = 16, oI = oT + MG_TX * MG_TY, oC = oI + (int)((tot + 1) / 2), n = oC + g_mgn * 8;
  if (n > cap_words) return 0;
  memset(out, 0, (size_t)n * 4);
  out[0] = 0x314C474Du; out[1] = g_mgn; out[2] = MG_TX; out[3] = MG_TY; out[4] = MG_TILE; out[5] = oT; out[6] = oI; out[7] = oC;
  out[8] = g_mg_bgon; out[9] = g_mg_bgrgb; out[10] = mg_fbits(g_mg_bg[0]); out[11] = mg_fbits(g_mg_bg[1]); out[12] = mg_fbits(g_mg_bg[2]); out[13] = mg_fbits(g_mg_bg[3]);
  for (int t = 0; t < MG_TX * MG_TY; t++) out[oT + t] = start[t] | (uint32_t)cnt[t] << 20;
  for (uint32_t j = 0; j < tot; j++) out[oI + j / 2] |= (uint32_t)idx[j] << (16 * (j & 1));
  memcpy(out + oC, g_mg, (size_t)g_mgn * 32);
  return n;
}
