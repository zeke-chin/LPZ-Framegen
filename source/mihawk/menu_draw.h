/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* LPZ Framegen - small menu: draws the whole panel (shapes + Inter text) into a premultiplied RGBA8
 * image; the menu shader only blends that image over the frame. Coordinates are 4K output pixels.
 * Plain C, no dependencies, so the same code can run on a PC for previews. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "menu_font.h"
#include "menu_gpu.h"
#include "menu_brand.h"   /* LPZ symbol and XRS "X" masks */

#define MD_MARGIN 60            /* transparent border around the panel (shadow) */
#define MD_PW 1080              /* panel width */
#define MD_OW (MD_PW + 2 * MD_MARGIN)
#define MD_OH_MAX 1464          /* maximum image height */
#define MD_PAD 76               /* inner margin */

enum { MD_HEADER, MD_TOGGLE, MD_VALUE, MD_ACTION, MD_LINK, MD_SECTION, MD_PRESET, MD_DESC, MD_HELP, MD_FOOTER, MD_GAP };
struct md_row {
  uint8_t kind, sel, on;          /* sel: cursor is here; on: switch is on */
  int8_t bar_n, bar_k;            /* segment bar (resolution, sharpness): n segments, k lit; n = 0: no bar */
  uint8_t dim_value, warn;        /* value in grey (shortcuts); value in orange ("restart") */
  const char *label, *value;      /* HEADER: label = subtitle, value = version. PRESET: label = name, bar_n/bar_k = dots.
 * FOOTER: label = "Close"/"Back", value = text on the right. GAP: bar_n = height */
};
struct md_view { int n; struct md_row r[24]; };

/* pixels (premultiplied, packed R | G<<8 | B<<16 | A<<24) */
static uint32_t *g_md_buf; static int g_md_w, g_md_h;
static int g_md_compact;
static int g_md_slim;      /* slim panel: 860 px, right-aligned in the box, 84 px rows */
#define MD_PW_SLIM 860
static inline void md_px(int x, int y, float r, float g, float b, float a) {   /* "over" with a non-premultiplied colour */
  if ((unsigned)x >= (unsigned)g_md_w || (unsigned)y >= (unsigned)g_md_h || a <= 0.0f) return;
  if (a > 1.0f) a = 1.0f;
  uint32_t *p = &g_md_buf[y * g_md_w + x], d = *p;
  float dr = (d & 255) / 255.0f, dg = ((d >> 8) & 255) / 255.0f, db = ((d >> 16) & 255) / 255.0f, da = (d >> 24) / 255.0f;
  float k = 1.0f - a;
  dr = r * a + dr * k; dg = g * a + dg * k; db = b * a + db * k; da = a + da * k;
  *p = (uint32_t)(dr * 255.0f + 0.5f) | (uint32_t)(dg * 255.0f + 0.5f) << 8 | (uint32_t)(db * 255.0f + 0.5f) << 16 | (uint32_t)(da * 255.0f + 0.5f) << 24;
}
static inline float md_clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
/* distance to a rounded rectangle (negative inside) */
static float md_sd_rrect(float px, float py, float x0, float y0, float x1, float y1, float rad) {
  float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
  float qx = fabsf(px - cx) - hx, qy = fabsf(py - cy) - hy;
  float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
  float in = qx > qy ? qx : qy; if (in > 0) in = 0;
  return sqrtf(ox * ox + oy * oy) + in - rad;
}
static void md_rrect(float x0, float y0, float x1, float y1, float rad, float r, float g, float b, float a) {
  for (int y = (int)y0 - 1; y <= (int)y1 + 1; y++) for (int x = (int)x0 - 1; x <= (int)x1 + 1; x++) {
    float d = md_sd_rrect(x + 0.5f, y + 0.5f, x0, y0, x1, y1, rad);
    md_px(x, y, r, g, b, a * md_clamp01(0.5f - d));
  }
}
static void md_rrect_stroke(float x0, float y0, float x1, float y1, float rad, float w, float r, float g, float b, float a) {
  for (int y = (int)y0 - 2; y <= (int)y1 + 2; y++) for (int x = (int)x0 - 2; x <= (int)x1 + 2; x++) {
    float d = fabsf(md_sd_rrect(x + 0.5f, y + 0.5f, x0, y0, x1, y1, rad)) - w * 0.5f;
    md_px(x, y, r, g, b, a * md_clamp01(0.5f - d));
  }
}
static void md_shadow(float x0, float y0, float x1, float y1, float rad, float blur, float a) {
  for (int y = (int)(y0 - blur); y <= (int)(y1 + blur); y++) for (int x = (int)(x0 - blur); x <= (int)(x1 + blur); x++) {
    float d = md_sd_rrect(x + 0.5f, y + 0.5f, x0, y0, x1, y1, rad);
    float t = d < 0 ? 1.0f : 1.0f - md_clamp01(d / blur); md_px(x, y, 0, 0, 0, a * t * t);   /* shade the inside too, so no unshaded strip shows next to the panel */
  }
}
static void md_line(float ax, float ay, float bx, float by, float w, float r, float g, float b, float a) {   /* thick segment */
  float x0 = (ax < bx ? ax : bx) - w, x1 = (ax > bx ? ax : bx) + w, y0 = (ay < by ? ay : by) - w, y1 = (ay > by ? ay : by) + w;
  float vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
  for (int y = (int)y0; y <= (int)y1; y++) for (int x = (int)x0; x <= (int)x1; x++) {
    float px = x + 0.5f - ax, py = y + 0.5f - ay, t = l2 > 0 ? md_clamp01((px * vx + py * vy) / l2) : 0;
    float dx = px - vx * t, dy = py - vy * t, d = sqrtf(dx * dx + dy * dy) - w * 0.5f;
    md_px(x, y, r, g, b, a * md_clamp01(0.5f - d));
  }
}
/* coverage mask (symbol, XRS "X") in the given colour; returns the width */
static int md_mask(const struct mb_mask *m, int x, int y, float r, float g, float b, float a) {
  for (int j = 0; j < m->h; j++) for (int i = 0; i < m->w; i++) { uint8_t c = m->d[j * m->w + i]; if (c) md_px(x + i, y + j, r, g, b, a * c / 255.0f); }
  return m->w;
}
/* text */
// Reuse the GPU atlas in CPU memory for the compact menu's CJK masks.
// The original Inter glyphs keep their exact metrics and pixel data.
static const struct mg_glyph *md_cjk(const struct mf_font *f, uint32_t c) {
  return mg_find(f->size >= 40 ? MGF_S24 : f->size <= 28 ? MGF_S16 : MGF_R21, c);
}
static int md_text_w(const struct mf_font *f, const char *s) {
  int w = 0;
  while (*s) {
    uint32_t c = mg_utf8(&s);
    if (c >= MF_FIRST && c <= MF_LAST) w += f->g[c - MF_FIRST].adv;
    else if (c > 255) { const struct mg_glyph *g = md_cjk(f, c); if (g) w += (int)g->adv; }
  }
  return w;
}
/* align: 0 left, 1 right (x = right edge), 2 centre. y = baseline */
static int md_text(const struct mf_font *f, int x, int y, const char *s, int align, float r, float g, float b, float a) {
  int w = md_text_w(f, s);
  if (align == 1) x -= w; else if (align == 2) x -= w / 2;
  while (*s) {
    uint32_t c = mg_utf8(&s);
    if (c > 255) {
      const struct mg_glyph *gl = md_cjk(f, c);
      if (!gl) continue;
      for (int j = 0; j < gl->h; j++) for (int i = 0; i < gl->w; i++) {
        uint8_t cov = MG_ATLAS[(gl->ay + j) * MG_AW + gl->ax + i];
        if (cov) md_px(x + gl->bx + i, y + gl->by + j, r, g, b, a * cov / 255.0f);
      }
      x += (int)gl->adv;
      continue;
    }
    if (c < MF_FIRST || c > MF_LAST) continue;
    const struct mf_glyph *gl = &f->g[c - MF_FIRST];
    for (int j = 0; j < gl->h; j++) for (int i = 0; i < gl->w; i++) {
      uint8_t cov = MF_DATA[gl->off + j * gl->w + i];
      if (cov) md_px(x + gl->bx + i, y + gl->by + j, r, g, b, a * cov / 255.0f);
    }
    x += gl->adv;
  }
  return w;
}
/* baseline for text vertically centred on yc */
static int md_base(const struct mf_font *f, int yc) { return yc + (f->ascent - f->descent) / 2 - f->descent / 6; }

/* colours */
/* cyan #20D6E8 as the only accent, graphite #0B0D12, card #12151C, dim text #7A8492 */
#define C_WHITE 0.949f, 0.961f, 0.973f
#define C_TXT   0.870f, 0.886f, 0.910f
#define C_DIM   0.478f, 0.518f, 0.573f
#define C_FAINT 0.333f, 0.365f, 0.416f
#define C_ACC   0.125f, 0.839f, 0.910f
#define C_ACC_D 0.071f, 0.082f, 0.110f
#define C_GREEN 0.125f, 0.839f, 0.910f
#define C_OFF   0.200f, 0.220f, 0.263f
#define C_WARN  1.000f, 0.700f, 0.300f

static void md_toggle(int xr, int yc, int on) {
  int w = 112, h = 58;
  if (on) md_rrect(xr - w, yc - h / 2, xr, yc + h / 2, h / 2, C_GREEN, 1); else md_rrect(xr - w, yc - h / 2, xr, yc + h / 2, h / 2, C_OFF, 1);
  float kx = on ? xr - h / 2 : xr - w + h / 2;
  if (on) md_rrect(kx - 23, yc - 23, kx + 23, yc + 23, 23, 0.043f, 0.051f, 0.071f, 1); else md_rrect(kx - 23, yc - 23, kx + 23, yc + 23, 23, C_DIM, 1);
}
static void md_focus(float x0, float y0, float x1, float y1, float rad) { md_rrect_stroke(x0, y0, x1, y1, rad, 3, C_ACC, 1); }
static void md_chevron(float x, float yc, int dir, float r, float g, float b, float a) {   /* dir: +1 ">" , -1 "<" */
  md_line(x - 7 * dir, yc - 15, x + 7 * dir, yc, 6, r, g, b, a); md_line(x + 7 * dir, yc, x - 7 * dir, yc + 15, 6, r, g, b, a);
}
static void md_key(int x, int y, int cross) {   /* pad button: cross or circle inside a ring */
  md_rrect_stroke(x, y, x + 52, y + 52, 26, 4, 0.82f, 0.84f, 0.87f, 1);
  if (cross) { md_line(x + 18, y + 18, x + 34, y + 34, 5, C_WHITE, 1); md_line(x + 34, y + 18, x + 18, y + 34, 5, C_WHITE, 1); }
  else md_rrect_stroke(x + 15, y + 15, x + 37, y + 37, 11, 4, C_WHITE, 1);
}
static void md_segs(int right, int yc, int n, int k, int w) {
  for (int i = 0; i < n; i++) {
    int sx = right - (n - i) * (w + 12);
    if (i <= k) md_rrect(sx, yc - 7, sx + w, yc + 7, 7, C_ACC, 1); else md_rrect(sx, yc - 7, sx + w, yc + 7, 7, C_OFF, 1);
  }
}
/* height of each row kind */
static int md_row_h(const struct md_row *r) {
  switch (r->kind) {
    case MD_HEADER: return r->on ? (g_md_slim ? 120 : 130) : (r->label ? 270 : 220);   /* on = short header (inner pages) */ case MD_SECTION: return 64; case MD_PRESET: return 200; case MD_DESC: return 48;
    case MD_HELP: return g_md_slim ? 50 : 64; case MD_FOOTER: return g_md_slim ? 116 : 110; case MD_GAP: return r->bar_n; default: return g_md_slim ? 84 : g_md_compact ? 80 : 100;
  }
}
/* Draws the whole view; returns the image height used (panel + margins). */
static int md_render(uint32_t *buf, int w, int h, const struct md_view *v) {
  g_md_buf = buf; g_md_w = w; g_md_h = h;
  g_md_compact = 0;   /* page does not fit: option rows of 88 px */
  int ph = 0; for (int i = 0; i < v->n; i++) ph += md_row_h(&v->r[i]);
  if (ph + 70 > h - 2 * MD_MARGIN) { g_md_compact = 1; ph = 0; for (int i = 0; i < v->n; i++) ph += md_row_h(&v->r[i]); }
  ph += g_md_slim ? 36 : 70;                                  /* bottom padding */
  if (ph > h - 2 * MD_MARGIN) ph = h - 2 * MD_MARGIN;
  int pw = g_md_slim ? MD_PW_SLIM : MD_PW;
  float X0 = MD_OW - MD_MARGIN - pw, Y0 = MD_MARGIN, X1 = X0 + pw, Y1 = Y0 + ph;   /* right-aligned: the screen margin does not change */
  /* the backdrop (shadow, panel, glow, border) only depends on the page height: draw once and copy */
  static uint32_t base[MD_OW * MD_OH_MAX]; static int base_ph = -1; int key = ph + (g_md_slim << 16);   /* the cache key includes the mode */
  int cache = w == MD_OW && h == MD_OH_MAX;
  if (cache && base_ph == key) memcpy(buf, base, sizeof base);
  else {
  memset(buf, 0, (size_t)w * h * 4);
  md_shadow(X0 + 8, Y0 + 24, X1 + 8, Y1 + 24, 44, 50, 0.55f);
  md_rrect(X0, Y0, X1, Y1, 44, 0.043f, 0.051f, 0.071f, 0.96f);   /* panel */
  md_rrect_stroke(X0, Y0, X1, Y1, 44, 2, 1, 1, 1, 0.08f);
  md_rrect(X0 + 44, Y0, X0 + 44 + 120, Y0 + 4, 2, C_ACC, 1);   /* cyan stroke at the top */
  if (cache) { memcpy(base, buf, sizeof base); base_ph = key; }
  }
  int pad = g_md_slim ? 58 : MD_PAD;
  int x = (int)X0 + pad, xr = (int)X1 - pad, y = (int)Y0 + (g_md_slim ? 24 : 40);
  for (int i = 0; i < v->n; i++) {
    const struct md_row *r = &v->r[i]; int rh = md_row_h(r), yc = y + rh / 2;
    switch (r->kind) {
    case MD_HEADER: {
      /* symbol + "LPZ Framegen"; inner page: symbol + page name */
      int tx = x + md_mask(&MB_SYM, x, y + 92 - 60, C_ACC, 1) + 22;
      if (r->on && r->label) md_text(&F_TITLE_S, tx, y + 92, r->label, 0, C_WHITE, 1);
      else { tx += md_text(&F_TITLE_B, tx, y + 92, "LPZ", 0, C_WHITE, 1) + 16; md_text(&F_TITLE_S, tx, y + 92, "Framegen", 0, C_WHITE, 1); }
      if (r->value) {
        int vw = md_text_w(&F_VER, r->value) + 44;
        md_rrect_stroke(xr - vw, y + 40, xr, y + 90, 25, 2, C_DIM, 0.8f);
        md_text(&F_VER, xr - vw / 2, y + 75, r->value, 2, C_DIM, 1);
      }
      if (!r->on) {   /* "powered by XRS" under the title */
        int px = tx - md_text_w(&F_TITLE_B, "LPZ") - 16, by = y + 150;
        px += md_text(&F_DESC, px, by, "powered by ", 0, C_DIM, 1);
        px += md_mask(&MB_X_SM, px, by - 26, C_ACC, 1) + 2;
        md_text(&F_VALUE, px, by, "RS", 0, C_WHITE, 1);
        if (r->label) md_text(&F_DESC, x, by + 52, r->label, 0, C_FAINT, 1);
      }
    } break;
    case MD_SECTION: md_text(&F_SMALL, x, yc + 10, r->label, 0, C_FAINT, 1); break;
    case MD_TOGGLE: case MD_VALUE: case MD_ACTION: case MD_LINK: {
      if (r->sel) { int hh = g_md_compact ? 38 : 46; md_rrect(x - 30, yc - hh, xr + 30, yc + hh, 24, C_ACC, 0.10f); md_focus(x - 30, yc - hh, xr + 30, yc + hh, 24); md_rrect(x - 30, yc - hh + 14, x - 24, yc + hh - 14, 3, C_ACC, 1); }
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), r->label, 0, C_WHITE, 1);
      int vr = xr;
      if (r->kind == MD_TOGGLE) md_toggle(xr, yc, r->on);
      else if (r->kind == MD_LINK) md_chevron(xr - 10, yc, 1, C_DIM, 1);
      else if (r->kind == MD_VALUE && r->value) {
        int arrows = r->sel && !r->on;   /* on = 1: value without arrows (action) */
        if (arrows) { md_chevron(xr - 8, yc, 1, C_WHITE, 1); vr = xr - 40; }
        int vw;
        if (r->warn) vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_WARN, 1);
        else if (r->dim_value) vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_DIM, 1);
        else if (!strncmp(r->value, "XRS", 3)) {   /* XRS "X" mask instead of the letter */
          int tw = md_text_w(&F_VALUE, r->value + 1), bx = vr - tw, by = md_base(&F_VALUE, yc);
          md_text(&F_VALUE, bx, by, r->value + 1, 0, C_TXT, 1);
          md_mask(&MB_X_SM, bx - MB_X_SM.w - 2, by - 28, C_ACC, 1); vw = tw + MB_X_SM.w + 2;
        } else vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_TXT, 1);
        if (arrows) md_chevron(vr - vw - 30, yc, -1, C_WHITE, 1);
        if (r->bar_n > 0) md_segs(vr - vw - (arrows ? 70 : 34), yc, r->bar_n, r->bar_k, r->bar_n > 4 ? 34 : 70);
      }
    } break;
    case MD_PRESET: {
      int ch = 130, py = y + 10;
      md_rrect(x, py, xr, py + ch, 28, 0.071f, 0.082f, 0.110f, 1); md_rrect_stroke(x, py, xr, py + ch, 28, 2, 1, 1, 1, 0.08f);
      if (r->sel) { md_rrect(x, py, xr, py + ch, 28, C_ACC, 0.08f); md_focus(x - 6, py - 6, xr + 6, py + ch + 6, 32); }
      md_text(&F_BIG, (x + xr) / 2, md_base(&F_BIG, py + ch / 2), r->label, 2, C_WHITE, 1);
      md_chevron(x + 44, py + ch / 2, -1, C_ACC, r->sel ? 1.0f : 0.45f);
      md_chevron(xr - 44, py + ch / 2, 1, C_ACC, r->sel ? 1.0f : 0.45f);
      int n = r->bar_n, k = r->bar_k, cx0 = (x + xr) / 2 - (n - 1) * 18;
      for (int j = 0; j < n; j++) {
        float rr = j == k ? 9 : 7, cxj = cx0 + j * 36, cy = py + ch + 34;
        if (j == k) md_rrect(cxj - rr, cy - rr, cxj + rr, cy + rr, rr, C_ACC, 1); else md_rrect(cxj - rr, cy - rr, cxj + rr, cy + rr, rr, 0.35f, 0.38f, 0.44f, 1);
      }
    } break;
    case MD_DESC: md_text(&F_DESC, x, md_base(&F_DESC, yc), r->label, 0, C_DIM, 1); break;
    case MD_HELP:
      if (r->warn) md_text(&F_KEYS, x, md_base(&F_KEYS, yc), r->label, 0, C_WARN, 1);
      else md_text(&F_KEYS, x, md_base(&F_KEYS, yc), r->label, 0, C_DIM, 1);
      break;
    case MD_FOOTER: {
      int ky = (int)Y1 - (g_md_slim ? 96 : 120), kx = x;
      md_key(kx, ky, 1); kx += 70; kx += md_text(&F_KEYS, kx, md_base(&F_KEYS, ky + 26), "Select", 0, C_DIM, 1) + 54;
      md_key(kx, ky, 0); kx += 70; md_text(&F_KEYS, kx, md_base(&F_KEYS, ky + 26), r->label ? r->label : "Close", 0, C_DIM, 1);
      if (r->value) md_text(&F_KEYS, xr, md_base(&F_KEYS, ky + 26), r->value, 1, C_FAINT, 1);
    } break;
    default: break;
    }
    y += rh;
  }
  return ph + 2 * MD_MARGIN;
}
