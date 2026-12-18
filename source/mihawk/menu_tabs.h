/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* LPZ Framegen - compact menu: main page (on/off, engine, preset, quick rows, "Full menu").
 * Same premultiplied RGBA8 image as menu_draw.h (1200x1464 box, blended by ovmenu.comp), built from
 * its primitives and fonts. One grid (4K pixels): inner margin 64, rows of 88, radius 24, gap of 24
 * between blocks. The panel grows downwards from the top so the title never moves. */
#pragma once
#include "menu_draw.h"
#define MT_PW 920               /* panel width */
#define MT_PAD 64               /* inner margin */
#define MT_ROW 88               /* option row */
#define MT_ROWS 80              /* row of the settings list */
#define MT_RAD 24               /* radius of every box */
#define MT_GAP 24               /* gap between blocks */
enum { MT_TOGGLE, MT_VALUE, MT_ACTION };
struct mt_row { uint8_t kind, on, dim, warn, noarrow; int8_t bar_n, bar_k; const char *label, *value; };
struct mt_view {
  int tab, focus, card, no_preset, powered, big;                                   /* active tab; item under the cursor (0 = the tabs) */
  const char *version;
  /* engine tab */
  int fg, compact; const char *engine; int eng_n, eng_k, eng_lock;   /* compact: single screen of the XRS-only build (powered by XRS + short list) */ const char *preset; int pre_n, pre_k; int preset_off;
  /* settings rows */
  int n; struct mt_row r[14];
  const char *help1, *help2; int help_warn;
  const char *close_label, *shortcut;
};
#define C_CARD 0.071f, 0.082f, 0.110f
static void mt_toggle(int xr, int yc, int on) {
  int w = 100, h = 52, k = 19;
  if (on) md_rrect(xr - w, yc - h / 2, xr, yc + h / 2, h / 2, C_ACC, 1); else md_rrect(xr - w, yc - h / 2, xr, yc + h / 2, h / 2, C_OFF, 1);
  float kx = on ? xr - h / 2 : xr - w + h / 2;
  if (on) md_rrect(kx - k, yc - k, kx + k, yc + k, k, 0.043f, 0.051f, 0.071f, 1); else md_rrect(kx - k, yc - k, kx + k, yc + k, k, C_DIM, 1);
}
static void mt_sel(int x0, int yc, int x1, int h) {   /* item under the cursor: faint cyan + thin outline */
  md_rrect(x0, yc - h / 2, x1, yc + h / 2, MT_RAD, C_ACC, 0.10f); md_rrect_stroke(x0, yc - h / 2, x1, yc + h / 2, MT_RAD, 3, C_ACC, 1);
}
/* Text with the XRS "X" mask in place of the letter X (engine name); align 0 left, 1 right, 2 centre; returns the width. */
static int mt_name(const struct mf_font *f, const struct mb_mask *xm, int x, int base, const char *s, int align, float r, float g, float b, float a) {
  int xrs = !strncmp(s, "XRS", 3), gap = 4;
  int w = xrs ? xm->w + gap + md_text_w(f, s + 1) : md_text_w(f, s);
  if (align == 1) x -= w; else if (align == 2) x -= w / 2;
  if (xrs) { md_mask(xm, x, base - xm->h, C_ACC, a); md_text(f, x + xm->w + gap, base, s + 1, 0, r, g, b, a); }   /* X at cap height, on the baseline */
  else md_text(f, x, base, s, 0, r, g, b, a);
  return w;
}
static void mt_dots(int xr, int yc, int n, int k) {
  for (int j = 0; j < n; j++) { float cx = xr - (n - 1 - j) * 28 - 6;
    if (j == k) md_rrect(cx - 7, yc - 7, cx + 7, yc + 7, 7, C_ACC, 1); else md_rrect(cx - 5, yc - 5, cx + 5, yc + 5, 5, C_OFF, 1); }
}
/* Selector block: small caption + card with the name centred and arrows at both ends. */
static int mt_card(int x, int xr, int y, const char *caption, const char *name, int n, int k, int sel, int off) {
  md_text(&F_SMALL, x, y + 26, caption, 0, C_FAINT, 1);
  if (n > 1) mt_dots(xr, y + 16, n, k);
  int cy = y + 44, ch = 112;
  md_rrect(x, cy, xr, cy + ch, MT_RAD, C_CARD, 1); md_rrect_stroke(x, cy, xr, cy + ch, MT_RAD, 2, 1, 1, 1, 0.07f);
  if (sel) { md_rrect(x, cy, xr, cy + ch, MT_RAD, C_ACC, 0.10f); md_rrect_stroke(x, cy, xr, cy + ch, MT_RAD, 3, C_ACC, 1); }
  float a = off ? 0.45f : 1.0f;
  mt_name(&F_BIG, &MB_X_BIG, (x + xr) / 2, md_base(&F_BIG, cy + ch / 2), name, 2, C_WHITE, a);
  if (!off) { md_chevron(x + 40, cy + ch / 2, -1, C_ACC, sel ? 1.0f : 0.40f); md_chevron(xr - 40, cy + ch / 2, 1, C_ACC, sel ? 1.0f : 0.40f); }
  return 44 + ch;
}
/* Preset: large card, name centred, arrows at both ends, dots below. */
#define MT_PCH 150
static int mt_preset(int x, int xr, int y, const char *name, int n, int k, int sel, int off) {
  md_rrect(x, y, xr, y + MT_PCH, MT_RAD + 4, C_CARD, 1); md_rrect_stroke(x, y, xr, y + MT_PCH, MT_RAD + 4, 2, 1, 1, 1, 0.07f);
  if (sel) { md_rrect(x, y, xr, y + MT_PCH, MT_RAD + 4, C_ACC, 0.10f); md_rrect_stroke(x, y, xr, y + MT_PCH, MT_RAD + 4, 3, C_ACC, 1); }
  float a = off ? 0.45f : 1.0f; int yc = y + MT_PCH / 2;
  md_text(&F_BIG, (x + xr) / 2, md_base(&F_BIG, yc), name, 2, C_WHITE, a);
  if (!off) { md_chevron(x + 44, yc, -1, C_ACC, sel ? 1.0f : 0.40f); md_chevron(xr - 44, yc, 1, C_ACC, sel ? 1.0f : 0.40f); }
  if (n > 1) { int cx0 = (x + xr) / 2 + (n - 1) * 14; mt_dots(cx0 + 6, y + MT_PCH + 26, n, k); }
  return MT_PCH + 48;
}
/* Content height of each tab (the panel grows downwards). */
static int mt_height(const struct mt_view *v) {
  int h = 28 + 96 + 16;                                          /* top, title, spacing */
#define MT_FGB 168   /* frame generation card (compact screen) */
  if (v->compact) h += 44 + 12 + MT_FGB + MT_GAP + (v->n - 1) * MT_ROWS;   /* powered by XRS + block + list */
  else if (v->tab == 0) h += (v->powered ? 44 : 0) + (v->card ? 12 + MT_FGB + MT_GAP : MT_ROW) + MT_ROW + MT_GAP + v->n * MT_ROW + MT_ROW;   /* frame gen, engine, quick rows, Full menu */
  else h += v->n * MT_ROWS;
  h += MT_GAP + 2 * 44 + 16 + 96;                                 /* help (2 fixed lines), footer */
  return h;
}
static int mt_render(uint32_t *buf, int w, int h, const struct mt_view *v) {
  g_md_buf = buf; g_md_w = w; g_md_h = h;
  int ph = mt_height(v); if (ph > h - 2 * MD_MARGIN) ph = h - 2 * MD_MARGIN;
  float X0 = w - MD_MARGIN - MT_PW, Y0 = MD_MARGIN, X1 = X0 + MT_PW, Y1 = Y0 + ph;
  static uint32_t base[MD_OW * MD_OH_MAX]; static int base_key = -1;   /* backdrop (panel, border) cached per height */
  int cache = w == MD_OW && h == MD_OH_MAX;
  if (cache && base_key == ph) memcpy(buf, base, sizeof base);
  else {
    memset(buf, 0, (size_t)w * h * 4);
    /* no shadow behind the panel */
    md_rrect(X0, Y0, X1, Y1, 40, 0.043f, 0.051f, 0.071f, 0.96f);
    md_rrect_stroke(X0, Y0, X1, Y1, 40, 2, 1, 1, 1, 0.08f);
    if (cache) { memcpy(base, buf, sizeof base); base_key = ph; }
  }
  int x = (int)X0 + MT_PAD, xr = (int)X1 - MT_PAD, y = (int)Y0 + 28;
  /* title: symbol + LPZ Framegen, version on the right, all centred on the same 96 px line */
  { int yc = y + 48, base_y = md_base(&F_TITLE_B, yc);
    int tx = x + md_mask(&MB_SYM, x, yc - MB_SYM.h / 2, C_ACC, 1) + 20;
    if (v->tab) md_text(&F_TITLE_S, tx, base_y, menu_tr("Settings"), 0, C_WHITE, 1);
    else { tx += md_text(&F_TITLE_B, tx, base_y, "LPZ", 0, C_WHITE, 1) + 14; md_text(&F_TITLE_S, tx, base_y, "Framegen", 0, C_WHITE, 1); }
    if (v->version) { int vw = md_text_w(&F_VER, v->version) + 40;
      md_rrect_stroke(xr - vw, yc - 24, xr, yc + 24, 24, 2, C_DIM, 0.8f); md_text(&F_VER, xr - vw / 2, md_base(&F_VER, yc), v->version, 2, C_DIM, 1); }
    if (v->compact || v->powered) { int px = x + MB_SYM.w + 20, by = y + 96 + 30;   /* "powered by XRS" aligned with the title text */
      px += md_text(&F_DESC, px, by, menu_tr("powered by "), 0, C_DIM, 1);
      px += md_mask(&MB_X_SM, px, by - MB_X_SM.h, C_ACC, 1) + 3;
      md_text(&F_VALUE, px, by, "RS", 0, C_WHITE, 1); } }
  y += 96 + 16 + (v->compact || v->powered ? 44 : 0);
  if (v->tab == 0 && !v->compact) {
    if (v->card) { y += 12; int sel = v->focus == 1, on = v->fg, yc = y + MT_FGB / 2, rad = MT_RAD + 8;
      if (sel) md_rrect_stroke(x - 10, y - 10, xr + 10, y + MT_FGB + 10, rad + 10, 2, C_ACC, 0.85f);
      md_rrect(x, y, xr, y + MT_FGB, rad, C_CARD, 1);
      if (on) { md_rrect(x, y, xr, y + MT_FGB, rad, C_ACC, 0.16f); md_rrect_stroke(x, y, xr, y + MT_FGB, rad, 3, C_ACC, 1); } else md_rrect_stroke(x, y, xr, y + MT_FGB, rad, 2, C_OFF, 1);
      int nx = x + 40; int nw = md_text(&F_TITLE_B, nx, md_base(&F_TITLE_B, yc - 10), on ? "60" : "30", 0, on ? 0.125f : 0.478f, on ? 0.839f : 0.518f, on ? 0.910f : 0.573f, 1);
      if (on) md_text(&F_SMALL, nx + nw / 2, md_base(&F_SMALL, yc + 40), "FPS", 2, C_ACC, 1); else md_text(&F_SMALL, nx + nw / 2, md_base(&F_SMALL, yc + 40), "FPS", 2, C_DIM, 1);
      int dx = nx + nw + 36; md_rrect(dx, yc - 44, dx + 2, yc + 44, 1, 1, 1, 1, 0.08f); int tx = dx + 36;
      if (on) md_text(&F_LABEL, tx, md_base(&F_LABEL, yc - 22), menu_tr("Frame generation"), 0, C_WHITE, 1); else md_text(&F_LABEL, tx, md_base(&F_LABEL, yc - 22), menu_tr("Frame generation"), 0, C_DIM, 1);
      { int bw = 88, bh = 40, by = yc + 12;
        if (on) { md_rrect(tx, by, tx + bw, by + bh, bh / 2, C_ACC, 1); md_text(&F_SMALL, tx + bw / 2, md_base(&F_SMALL, by + bh / 2), menu_tr("ON"), 2, 0.043f, 0.051f, 0.071f, 1); }
        else { md_rrect_stroke(tx, by, tx + bw, by + bh, bh / 2, 2, C_DIM, 1); md_text(&F_SMALL, tx + bw / 2, md_base(&F_SMALL, by + bh / 2), menu_tr("OFF"), 2, C_DIM, 1); } }
      { int w = 132, h = 68, k = 26, rx = xr - 32;
        if (on) md_rrect(rx - w, yc - h / 2, rx, yc + h / 2, h / 2, C_ACC, 1); else md_rrect(rx - w, yc - h / 2, rx, yc + h / 2, h / 2, C_OFF, 1);
        float kx = on ? rx - h / 2 : rx - w + h / 2;
        if (on) md_rrect(kx - k, yc - k, kx + k, yc + k, k, 0.043f, 0.051f, 0.071f, 1); else md_rrect(kx - k, yc - k, kx + k, yc + k, k, C_DIM, 1); }
      y += MT_FGB + MT_GAP; }
    else { int yc = y + MT_ROW / 2; if (v->focus == 1) mt_sel(x - 24, yc, xr + 24, MT_ROW - 8);
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), menu_tr("Frame generation"), 0, C_WHITE, 1); mt_toggle(xr, yc, v->fg); y += MT_ROW; }
    { int yc = y + MT_ROW / 2, sel = v->focus == 2; if (sel) mt_sel(x - 24, yc, xr + 24, MT_ROW - 8);   /* engine: compact row */
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), menu_tr("Engine"), 0, C_WHITE, 1);
      float ca = sel ? 1.0f : 0.45f; int vr = v->eng_lock ? xr : xr - 36; if (!v->eng_lock) md_chevron(xr - 8, yc, 1, C_ACC, ca);   /* arrows always visible: the value can be changed */
      int vw = mt_name(&F_LABEL, &MB_X_BIG, vr, md_base(&F_LABEL, yc), v->engine, 1, C_WHITE, 1);   /* same weight as the label */
      if (!v->eng_lock) md_chevron(vr - vw - 28, yc, -1, C_ACC, ca);
      y += MT_ROW + MT_GAP; }
    int fo = 3;   /* quick rows (preset, counter) + Full menu */
    for (int i = 0; i < v->n; i++, fo++) { const struct mt_row *r = &v->r[i]; int yc = y + MT_ROW / 2, sel = v->focus == fo;
      if (sel) mt_sel(x - 24, yc, xr + 24, MT_ROW - 8);
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), r->label, 0, C_WHITE, 1);
      float ca = sel ? 1.0f : 0.45f; int vr = xr - 36; md_chevron(xr - 8, yc, 1, C_ACC, ca);
      int vw = md_text(&F_LABEL, vr, md_base(&F_LABEL, yc), r->value ? r->value : "", 1, C_WHITE, 1);
      md_chevron(vr - vw - 28, yc, -1, C_ACC, ca); y += MT_ROW; }
    { int yc = y + MT_ROW / 2, sel = v->focus == fo; if (sel) mt_sel(x - 24, yc, xr + 24, MT_ROW - 8);   /* opens the big menu */
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), menu_tr("Full menu"), 0, C_WHITE, 1);
      md_text(&F_VALUE, xr - 36, md_base(&F_VALUE, yc), menu_tr("All settings"), 1, C_DIM, 1); md_chevron(xr - 8, yc, 1, C_ACC, sel ? 1.0f : 0.45f); y += MT_ROW; }
  } else {
    int i0 = 0;
    if (v->compact && v->n > 0) {   /* first row (frame generation): a card that lights up when on */
      y += 12;   /* room for the cursor ring */
      const struct mt_row *r = &v->r[0]; int sel = v->focus == 1, on = r->on, yc = y + MT_FGB / 2, rad = MT_RAD + 8;
      if (sel) md_rrect_stroke(x - 10, y - 10, xr + 10, y + MT_FGB + 10, rad + 10, 2, C_ACC, 0.85f);   /* cursor: outer ring */
      md_rrect(x, y, xr, y + MT_FGB, rad, C_CARD, 1);
      if (on) { md_rrect(x, y, xr, y + MT_FGB, rad, C_ACC, 0.16f); md_rrect_stroke(x, y, xr, y + MT_FGB, rad, 3, C_ACC, 1); }
      else md_rrect_stroke(x, y, xr, y + MT_FGB, rad, 2, C_OFF, 1);
      /* left: large 60 / 30 FPS */
      int nx = x + 40;
      int nw = md_text(&F_TITLE_B, nx, md_base(&F_TITLE_B, yc - 10), on ? "60" : "30", 0, on ? 0.125f : 0.478f, on ? 0.839f : 0.518f, on ? 0.910f : 0.573f, 1);
      if (on) md_text(&F_SMALL, nx + nw / 2, md_base(&F_SMALL, yc + 40), "FPS", 2, C_ACC, 1); else md_text(&F_SMALL, nx + nw / 2, md_base(&F_SMALL, yc + 40), "FPS", 2, C_DIM, 1);
      /* thin divider */
      int dx = nx + nw + 36; md_rrect(dx, yc - 44, dx + 2, yc + 44, 1, 1, 1, 1, 0.08f);
      /* middle: name + ON/OFF badge */
      int tx = dx + 36;
      if (on) md_text(&F_LABEL, tx, md_base(&F_LABEL, yc - 22), r->label, 0, C_WHITE, 1); else md_text(&F_LABEL, tx, md_base(&F_LABEL, yc - 22), r->label, 0, C_DIM, 1);
      { int bw = 88, bh = 40, by = yc + 12;
        if (on) { md_rrect(tx, by, tx + bw, by + bh, bh / 2, C_ACC, 1); md_text(&F_SMALL, tx + bw / 2, md_base(&F_SMALL, by + bh / 2), menu_tr("ON"), 2, 0.043f, 0.051f, 0.071f, 1); }
        else { md_rrect_stroke(tx, by, tx + bw, by + bh, bh / 2, 2, C_DIM, 1); md_text(&F_SMALL, tx + bw / 2, md_base(&F_SMALL, by + bh / 2), menu_tr("OFF"), 2, C_DIM, 1); } }
      /* right: large switch */
      { int w = 132, h = 68, k = 26, rx = xr - 32;
        if (on) md_rrect(rx - w, yc - h / 2, rx, yc + h / 2, h / 2, C_ACC, 1); else md_rrect(rx - w, yc - h / 2, rx, yc + h / 2, h / 2, C_OFF, 1);
        float kx = on ? rx - h / 2 : rx - w + h / 2;
        if (on) md_rrect(kx - k, yc - k, kx + k, yc + k, k, 0.043f, 0.051f, 0.071f, 1); else md_rrect(kx - k, yc - k, kx + k, yc + k, k, C_DIM, 1); }
      y += MT_FGB + MT_GAP; i0 = 1;
    }
    for (int i = i0; i < v->n; i++) {
      const struct mt_row *r = &v->r[i]; int yc = y + MT_ROWS / 2, sel = v->focus == i + 1;
      if (sel) mt_sel(x - 24, yc, xr + 24, MT_ROWS - 8);
      md_text(&F_LABEL, x, md_base(&F_LABEL, yc), r->label, 0, C_WHITE, 1);
      if (r->kind == MT_TOGGLE) mt_toggle(xr, yc, r->on);
      else if (r->value) {
        int arrows = sel && !r->noarrow && r->kind == MT_VALUE, vr = arrows ? xr - 36 : xr;
        if (arrows) md_chevron(xr - 8, yc, 1, C_ACC, 1);
        int vw;
        if (r->warn) vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_WARN, 1);
        else if (r->dim) vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_DIM, 1);
        else vw = md_text(&F_VALUE, vr, md_base(&F_VALUE, yc), r->value, 1, C_TXT, 1);
        if (arrows) md_chevron(vr - vw - 28, yc, -1, C_ACC, 1);
        if (r->bar_n > 0) md_segs(vr - vw - (arrows ? 64 : 28), yc, r->bar_n, r->bar_k, 30);   /* same stroke on every bar */
      }
      y += MT_ROWS;
    }
  }
  /* help: always 2 lines; a thin line separates it from the footer */
  y += MT_GAP;
  md_text(&F_DESC, x, y + 32, v->help1 ? v->help1 : "", 0, C_DIM, 1);
  if (v->help_warn) md_text(&F_DESC, x, y + 76, v->help2 ? v->help2 : "", 0, C_WARN, 1);
  else md_text(&F_DESC, x, y + 76, v->help2 ? v->help2 : "", 0, C_DIM, 1);
  y += 2 * 44 + 16;
  md_rrect(x, y, xr, y + 2, 1, 1, 1, 1, 0.07f);
  { int ky = y + 22, kx = x;
    md_key(kx, ky, 1); kx += 68; kx += md_text(&F_KEYS, kx, md_base(&F_KEYS, ky + 26), menu_tr("Select"), 0, C_DIM, 1) + 48;
    md_key(kx, ky, 0); kx += 68; md_text(&F_KEYS, kx, md_base(&F_KEYS, ky + 26), v->close_label ? v->close_label : menu_tr("Close"), 0, C_DIM, 1);
    if (v->shortcut) md_text(&F_KEYS, xr, md_base(&F_KEYS, ky + 26), v->shortcut, 1, C_FAINT, 1); }
  return ph + 2 * MD_MARGIN;
}
